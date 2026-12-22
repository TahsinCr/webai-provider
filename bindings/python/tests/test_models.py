from __future__ import annotations

import asyncio
import threading
import unittest
from unittest.mock import AsyncMock, call

from webaiprovider.accounts import WebAIAccount
from webaiprovider.async_provider import AsyncWebAIProvider
from webaiprovider.errors import AmbiguousMatchError, RemoteNotFound, WebAIProviderError
from webaiprovider.provider import WebAIProvider
from webaiprovider.providers.chatgpt import ChatGPTModels
from webaiprovider.providers.claude import ClaudeModels
from webaiprovider.providers.gemini import GeminiModels
from webaiprovider.providers.grok import GrokModels
from webaiprovider.resources.model.collections import AsyncModelsCollection
from webaiprovider.resources.model.model import (
    EffortRef,
    EffortSet,
    ModelRef,
    ModelSelection,
)
from webaiprovider.resources.model.resolver import SelectionResolver
from webaiprovider.resources.model.types import Models, StaticModelCatalog


class CatalogTests(unittest.TestCase):
    def setUp(self) -> None:
        self.models = [
            ModelRef("chatgpt", f"model-{index}", f"Model {index}", rank=index - 1)
            for index in range(1, 6)
        ]
        self.efforts = tuple(
            EffortRef("chatgpt", "model-3", level, level.title(), rank=index)
            for index, level in enumerate(("low", "medium", "high"))
        )
        effort_set = EffortSet.from_refs(self.efforts, name="TestModelEfforts", default_id="medium")
        self.model = ModelRef(
            "chatgpt",
            "model-3",
            "Model 3",
            efforts=effort_set,
        )

    def test_policy_resolution_uses_rank_and_explicit_default(self) -> None:
        self.assertEqual(SelectionResolver.resolve(Models.LOW, self.models).id, "model-1")
        self.assertEqual(SelectionResolver.resolve(Models.MEDIUM, self.models).id, "model-3")
        self.assertEqual(SelectionResolver.resolve(Models.HIGH, self.models).id, "model-5")
        self.assertEqual(
            SelectionResolver.resolve(Models.AUTO, self.models, default_id="model-4").id,
            "model-4",
        )
        with self.assertRaises(RemoteNotFound):
            SelectionResolver.resolve(Models.AUTO, self.models)

        efforts = self.model.efforts.list()
        self.assertEqual(SelectionResolver.resolve(Models.LOW, efforts).id, "low")
        self.assertEqual(SelectionResolver.resolve(Models.MEDIUM, efforts).id, "medium")
        self.assertEqual(SelectionResolver.resolve(Models.HIGH, efforts).id, "high")

    def test_find_search_and_ambiguity(self) -> None:
        overlapping = [*self.models, ModelRef("chatgpt", "model-20", "model-2")]
        self.assertIs(SelectionResolver.resolve("model-2", overlapping), self.models[1])
        efforts = (
            EffortRef("chatgpt", "model-3", "low", "Quick"),
            EffortRef("chatgpt", "model-3", "low-plus", "Quick Plus"),
        )
        self.assertIs(SelectionResolver.resolve("low", efforts), efforts[0])
        self.assertEqual(SelectionResolver.resolve("Model 2", self.models).id, "model-2")
        with self.assertRaises(AmbiguousMatchError):
            SelectionResolver.resolve("Model", self.models)
        with self.assertRaises(RemoteNotFound):
            SelectionResolver.resolve("missing", self.models)
        self.assertEqual(self.model.efforts.find("Medium").id, "medium")
        self.assertEqual([item.id for item in self.model.efforts.search("i")], ["medium", "high"])

    def test_model_and_effort_form_one_typed_selection(self) -> None:
        medium = self.model.efforts.get("medium")
        selection = self.model.select(medium)
        self.assertIsInstance(selection, ModelSelection)
        self.assertIsNotNone(selection.effort)
        assert selection.effort is not None
        self.assertEqual((selection.model.id, selection.effort.id), ("model-3", "medium"))
        self.assertEqual(medium.model_id, selection.model.id)
        high = self.model.select(Models.HIGH)
        self.assertIsNotNone(high.effort)
        assert high.effort is not None
        self.assertEqual(high.effort.id, "high")
        self.assertIsNone(self.model.select(Models.AUTO).effort)

        with self.assertRaises(ValueError):
            ModelRef(
                "chatgpt",
                "model-3",
                efforts=EffortSet.from_refs((EffortRef("claude", "model-3", "high", "High"),)),
            )

    def test_static_catalogs_have_subscription_neutral_chat_models(self) -> None:
        chatgpt_ids = {model.id for model in ChatGPTModels.list()}
        self.assertEqual(
            chatgpt_ids,
            {
                "gpt-5-6-instant",
                "gpt-5-6-thinking",
                "gpt-5-6-t-mini",
                "gpt-6-instant",
                "gpt-6-thinking",
                "gpt-6-t-mini",
                "gpt-6-2",
                "gpt-6-2-instant",
                "gpt-6-2-thinking",
                "gpt-5.6-sol-wm",
                "gpt-5.6-terra-wm",
                "gpt-5.6-luna-wm",
                "gpt-6-astra-wm",
                "gpt-6-sol-wm",
                "gpt-6-luna-wm",
                "gpt-6.1-sol-wm",
                "gpt-6.1-terra-wm",
                "gpt-6-2-thinking-wm",
                "gpt-6.2-sol-wm",
                "gpt-6.2-astra-wm",
                "gpt-6.3-astra-wm",
            },
        )
        self.assertNotIn("gpt-5-6-mini", chatgpt_ids)
        self.assertNotIn("gpt-5-6", chatgpt_ids)
        self.assertNotIn("gpt-6", chatgpt_ids)
        self.assertNotIn("gpt-6-mini", chatgpt_ids)
        self.assertNotIn("gpt-6-astra", chatgpt_ids)
        medium = ChatGPTModels.GPT_6_2_THINKING.efforts.MEDIUM
        self.assertIsInstance(medium, EffortRef)
        self.assertEqual(medium.id, "standard")
        self.assertEqual(ChatGPTModels.GPT_6_2_THINKING.select(medium).effort, medium)

        claude_ids = {model.id for model in ClaudeModels.list()}
        self.assertEqual(
            claude_ids,
            {
                "claude-fable-5-2",
                "claude-opus-5-5",
                "claude-sonnet-5-6",
                "claude-sonnet-5-5",
                "claude-haiku-5-5",
                "claude-fable-5-1",
                "claude-fable-5",
                "claude-opus-5",
                "claude-opus-4-8",
                "claude-opus-4-7",
                "claude-opus-4-6",
                "claude-opus-4-5-20251101",
                "claude-opus-4-1-20250805-claude-ai",
                "claude-3-opus-20240229",
                "claude-sonnet-5",
                "claude-sonnet-4-6",
            },
        )
        self.assertEqual(ClaudeModels.FABLE_5_1.efforts.MEDIUM.id, "medium")
        self.assertEqual(ClaudeModels.OPUS_4_6.efforts.MAX.id, "max")
        self.assertEqual(ClaudeModels.OPUS_4_8.efforts.XHIGH.id, "xhigh")
        self.assertEqual(ClaudeModels.SONNET_5.efforts.MEDIUM_AUTO.id, "medium:auto")

        for catalog in (ChatGPTModels, ClaudeModels, GeminiModels, GrokModels):
            self.assertTrue(issubclass(catalog, StaticModelCatalog))
            self.assertTrue(all(model.provider == catalog.provider for model in catalog.list()))
            self.assertIsInstance(catalog.search(catalog.provider), list)

        self.assertEqual(GrokModels.GROK_3.name, "Grok 3")
        self.assertEqual(GrokModels.GROK_3.id, "fast")
        self.assertEqual(GrokModels.GROK_3.metadata["modelName"], "grok-3")
        self.assertEqual(
            tuple(model.id for model in GeminiModels.list()),
            (
                "gemini-helium",
                "gemini-neon",
                "gemini-carbon",
            ),
        )
        self.assertEqual(GeminiModels.NEON.name, "Gemini 4 Neon")
        self.assertEqual(GeminiModels.CARBON.name, "Gemini 4 Carbon")
        self.assertEqual(GeminiModels.HELIUM.name, "Gemini 4 Helium")
        self.assertEqual(
            [effort.id for effort in GeminiModels.HELIUM.efforts.list()],
            ["standard", "medium", "extended"],
        )

    def test_static_catalog_lookup_methods(self) -> None:
        model = ChatGPTModels.get("gpt-6-thinking")
        self.assertIs(model, ChatGPTModels["gpt-6-thinking"])
        self.assertEqual(ChatGPTModels.find("GPT-6 Thinking"), model)
        self.assertTrue(ChatGPTModels.contains(model))
        self.assertTrue(ChatGPTModels.contains(model.efforts.MEDIUM))
        self.assertFalse(ChatGPTModels.contains("unknown-model"))
        with self.assertRaises(RemoteNotFound):
            ChatGPTModels.get("unknown-model")


class DynamicCatalogTests(unittest.IsolatedAsyncioTestCase):
    async def test_provider_model_cache_is_reused_and_refreshable(self) -> None:
        from webaiprovider.resources.model import ModelCatalogState
        from webaiprovider.resources.model.model import (
            Model,
            ModelCatalog,
        )

        account = WebAIAccount("account-1", "chatgpt", {"session_token": "test"})
        catalog = ModelCatalog(
            ModelCatalogState.AVAILABLE,
            (Model("gpt-6-pro", "GPT-6 Pro"),),
        )
        provider = AsyncWebAIProvider(account)
        provider._prepare_session = AsyncMock()
        provider._load_catalog = AsyncMock(return_value=catalog)
        await provider.open()
        self.addAsyncCleanup(provider.close)

        self.assertEqual((await provider.models.list())[0].id, "gpt-6-pro")
        self.assertEqual((await provider.models.list())[0].id, "gpt-6-pro")
        provider._load_catalog.assert_awaited_once_with(force=False)
        await provider.models.refresh()
        self.assertEqual(
            provider._load_catalog.await_args_list,
            [call(force=False), call(force=True)],
        )

    async def test_closing_session_clears_the_model_catalog(self) -> None:
        from webaiprovider.resources.model import ModelCatalogState
        from webaiprovider.resources.model.model import ModelCatalog

        account = WebAIAccount("account-1", "chatgpt", {"session_token": "test"})
        provider = AsyncWebAIProvider(account)
        provider._prepare_session = AsyncMock()
        provider._load_catalog = AsyncMock(return_value=ModelCatalog(ModelCatalogState.AVAILABLE))
        async with provider:
            self.assertEqual(await provider.models.list(), [])
        with self.assertRaises(WebAIProviderError):
            await provider.models.list()
        provider._load_catalog.assert_awaited_once()

    async def test_account_catalog_is_cached_and_returns_same_typed_refs(self) -> None:
        loads = 0
        model = ModelRef(
            "claude",
            "claude-sonnet-5-5",
            "Claude Sonnet 5.5",
            efforts=EffortSet.from_refs(
                (EffortRef("claude", "claude-sonnet-5-5", "medium", "Medium"),),
                name="ClaudeSonnet55Efforts",
            ),
        )

        async def load(_refresh: bool = False) -> list[ModelRef]:
            nonlocal loads
            loads += 1
            return [model]

        catalog = AsyncModelsCollection(load)
        found = await catalog.find("Sonnet")
        self.assertEqual(found, model)
        self.assertEqual((await catalog.get(model.id)).efforts.get("medium").id, "medium")
        self.assertEqual([item.id for item in await catalog.search("5.5")], [model.id])
        self.assertEqual(loads, 1)

        selection = await catalog.resolve(ClaudeModels.SONNET_5_5.efforts.MEDIUM)
        self.assertEqual(selection.model.id, model.id)
        self.assertIsNotNone(selection.effort)
        assert selection.effort is not None
        self.assertEqual(selection.effort.id, "medium")

    async def test_empty_catalog_is_loaded_once_for_overlapping_queries(self) -> None:
        async def load(_force: bool):
            await asyncio.sleep(0)
            return []

        loader = AsyncMock(side_effect=load)
        catalog = AsyncModelsCollection(loader)
        self.assertEqual(
            await asyncio.gather(catalog.list(), catalog.first(), catalog.search("model")),
            [[], None, []],
        )
        self.assertEqual(await catalog.list(), [])
        loader.assert_awaited_once_with(False)

    async def test_failed_refresh_keeps_the_last_valid_catalog(self) -> None:
        loads = 0
        model = ModelRef("grok", "fast", "Grok 3")

        async def load(_refresh: bool = False) -> list[ModelRef]:
            nonlocal loads
            loads += 1
            if loads == 2:
                raise RuntimeError("temporary catalog failure")
            return [model]

        catalog = AsyncModelsCollection(load)
        self.assertEqual((await catalog.list())[0], model)
        with self.assertRaises(RuntimeError):
            await catalog.refresh()
        self.assertEqual((await catalog.list())[0], model)
        self.assertEqual(loads, 2)

    async def test_model_collection_ttl_reloads_after_expiry_for_async_and_sync(self) -> None:
        from webaiprovider import ModelsCollection

        now = 100.0
        first = ModelRef("gemini", "gemini-helium", "Gemini 4 Helium")
        second = ModelRef("gemini", "gemini-neon", "Gemini 4 Neon")
        async_calls: list[bool] = []

        async def async_load(force: bool) -> list[ModelRef]:
            async_calls.append(force)
            return [first] if len(async_calls) == 1 else [second]

        async_catalog = AsyncModelsCollection(async_load, ttl=300.0, clock=lambda: now)
        async_catalog._prime([first])
        self.assertEqual(await async_catalog.list(), [first])
        self.assertEqual(async_calls, [])

        now += 301.0
        self.assertEqual(await async_catalog.list(), [first])
        self.assertEqual(async_calls, [False])
        self.assertEqual(await async_catalog.refresh(), [second])
        self.assertEqual(async_calls, [False, True])

        sync_calls: list[bool] = []

        def sync_load(force: bool) -> list[ModelRef]:
            sync_calls.append(force)
            return [first] if len(sync_calls) == 1 else [second]

        sync_catalog = ModelsCollection(sync_load, ttl=300.0, clock=lambda: now)
        sync_catalog._prime([first])
        self.assertEqual(sync_catalog.list(), [first])
        self.assertEqual(sync_calls, [])

        now += 301.0
        self.assertEqual(sync_catalog.list(), [first])
        self.assertEqual(sync_calls, [False])
        self.assertEqual(sync_catalog.refresh(), [second])
        self.assertEqual(sync_calls, [False, True])


class BlockingCatalogTests(unittest.TestCase):
    def test_warm_catalog_uses_one_snapshot_during_invalidation(self):
        from webaiprovider import ModelsCollection

        class Catalog(ModelsCollection):
            def __getattribute__(self, name):
                value = super().__getattribute__(name)
                if name == "_snapshot":
                    self._clear()
                return value

        def reject_reload(_force):
            self.fail("A warm read must not reload")

        catalog = Catalog(reject_reload)
        catalog._prime(())
        self.assertEqual(catalog.list(), [])

    def test_loaded_catalog_lists_gets_and_resolves_on_caller_without_starting_loop(self):
        provider = WebAIProvider(WebAIAccount.from_cookies("grok", {}))
        self.addCleanup(provider.close)
        model = ModelRef("grok", "fast", "Grok 3")
        caller = threading.get_ident()
        loader_threads: list[int] = []

        def load(refresh: bool = False) -> list[ModelRef]:
            loader_threads.append(threading.get_ident())
            self.assertFalse(refresh)
            return [model]

        provider.models._loader = load

        self.assertEqual(provider.models.list(), [model])

        def predicate(item):
            self.assertEqual(threading.get_ident(), caller)
            return item is model

        self.assertFalse(hasattr(provider, "_loop"))
        self.assertEqual(provider.models.list(predicate, limit=1), [model])
        self.assertIs(provider.models.get(model.id), model)
        self.assertEqual(provider.models.resolve(model), ModelSelection(model))
        self.assertEqual(loader_threads, [caller])


class ChatModelLookupTests(unittest.TestCase):
    def test_lookup_keeps_chat_visibility_order_and_unknown_selection(self) -> None:
        from webaiprovider.resources.model import ModelCatalogState
        from webaiprovider.resources.model.model import (
            Model,
            ModelCatalog,
        )

        hidden = Model("shared", "Tool", chat_selectable=False)
        first = Model("shared", "First chat")
        second = Model("shared", "Second chat")
        catalog = ModelCatalog(ModelCatalogState.AVAILABLE, (hidden, first, second))
        self.assertIs(catalog.chat_model("shared"), first)
        self.assertIsNone(catalog.chat_model("missing"))
        self.assertIsNone(catalog.chat_model(None))
        self.assertIsNone(ModelCatalog(ModelCatalogState.UNKNOWN).chat_model("shared"))

    def test_model_and_effort_refs_are_frozen(self) -> None:
        from dataclasses import FrozenInstanceError

        model = ModelRef("chatgpt", "gpt-5", "GPT-5")
        effort = EffortRef("chatgpt", "gpt-5", "high", "High")
        with self.assertRaises(FrozenInstanceError):
            model.name = "Other"  # type: ignore[misc]
        with self.assertRaises(FrozenInstanceError):
            effort.name = "Low"  # type: ignore[misc]


if __name__ == "__main__":
    unittest.main()

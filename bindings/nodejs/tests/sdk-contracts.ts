import type {
  WebAIProvider,
  Response,
  Chat,
  Project,
  StreamEvent,
  Audio,
} from "../webaiprovider";
import {
  ChatGPTWebAIProvider,
  ClaudeWebAIProvider,
  GeminiWebAIProvider,
  GrokWebAIProvider,
  ChatGPTModels,
  ClaudeModels,
  GeminiModels,
  GrokModels,
  EventBus,
  ErrorPolicy,
  TimeoutError,
  StreamEventKind,
  ToolKind,
} from "../webaiprovider";

export async function sdkContracts(
  provider: WebAIProvider,
  project: Project,
  chat: Chat,
  chatgpt: ChatGPTWebAIProvider,
  claude: ClaudeWebAIProvider,
  gemini: GeminiWebAIProvider,
  grok: GrokWebAIProvider
) {
  const off = provider.addHook({
    before(_message, ctx) {
      ctx.prompt += "!";
      ctx.model = "chosen";
    },
  });
  const detach = chat.addHook({
    onEvent(ev, ctx) {
      ctx.metadata.kind = ev.kind;
    },
  });
  for (const message of chat.messages) console.log(message.channel, message.attachments);
  off();
  detach();

  const bus: EventBus = provider.events;
  const strictBus = new EventBus({ errorPolicy: ErrorPolicy.RAISE });
  strictBus.once({ name: "ping" }, (e) => console.log(e.timestampMs))();
  bus.subscribe(
    { resourceId: project.id, predicate: (e) => e.name.startsWith("project.") },
    (e) => console.log(e.relatedId)
  )();

  chat.ask("test").addHook({
    before(_, ctx) {
      return { ...ctx, prompt: "changed" };
    },
  });

  const audioSurface: Audio = provider.audio;
  audioSurface.inspect(Buffer.alloc(32), { filename: "clip.pcm", format: "pcm16" });
  const audio = await audioSurface.openStream(
    {},
    { delivery: "callback", onEvent(ev) { console.log(ev.text); } }
  );
  await audio.cancel();

  const local: Response | null = chat.responses.find("reply", { startsWith: true, last: true });
  const match: Chat | null = await provider.chats.find("item", { endsWith: true, single: true });
  void [local, match];

  const original: Promise<Response> = chat.send("old", {
    model: ChatGPTModels.GPT_6_THINKING.select(ChatGPTModels.GPT_6_THINKING.efforts[1]),
  });
  const op = chat.ask("new").addHook({
    onEvent(ev) {
      console.log(ev.kind);
    },
  });
  const stage: StreamEvent | null = await op.waitFor(StreamEventKind.OutputDelta, {
    timeoutMs: 100,
  });
  for await (const item of op) console.log(item.text);
  const response = await op.wait();
  for (const part of response.parts) if (part.type === "tool") console.log(part.event);
  const scoped: Chat[] = await project.chats.all({ limit: 5 });
  const report = await provider.research.start("fixture");
  await provider.research.wait(report, { intervalMs: 10 });
  for (const file of response.artifactDetails) if (file.content) file.readBytes();
  const merged: Chat[] = await provider.chats.allWithProjects({ limit: 5, concurrency: 2 });
  const first: Project | null = await provider.projects.first();

  // Concrete provider positive checks
  await chatgpt.projects.create("Scoped", "Inst", { memoryShare: false });
  await chatgpt.chats.send("hi", {
    model: ChatGPTModels.GPT_6_2_AUTO,
    tool: ToolKind.ImageGeneration,
  });
  await claude.chats.send("hi", { model: ClaudeModels.SONNET_5_5, tool: ToolKind.WebSearch });
  await gemini.chats.send("hi", { model: GeminiModels.HYDROGEN, tool: ToolKind.DeepResearch });
  await grok.chats.send("hi", { model: GrokModels.GROK_3, tool: ToolKind.ImageGeneration });
  const err = new TimeoutError("timed out");
  void err;

  // Negative compile-time narrowing checks
  // @ts-expect-error Invalid numeric event offset
  await op.waitFor(1, { after: "bad" });
  // @ts-expect-error Claude does not support moveToProject
  await claude.chats.moveToProject("c1", "p1");
  // @ts-expect-error Claude does not support ImageGeneration
  await claude.chats.send("hi", { tool: ToolKind.ImageGeneration });
  // @ts-expect-error Gemini does not support projects
  await gemini.projects.list();
  // @ts-expect-error Grok does not support branch
  await grok.chats.branch("c1", "m1");
  // @ts-expect-error Grok does not support DeepResearch
  await grok.chats.send("hi", { tool: ToolKind.DeepResearch });

  return { stage, original, scoped, first, merged };
}

import type { WebAIProvider, Response, Chat, Project, StreamEvent } from "../webaiprovider";
import { StreamEventKind } from "../webaiprovider";

export async function sdkContracts(provider: WebAIProvider, project: Project, chat: Chat) {
  const off = provider.addHook({ before(_message, ctx) { ctx.prompt += "!"; ctx.model = "chosen"; } });
  const detach = chat.addHook({ onEvent(ev, ctx) { ctx.metadata.kind = ev.kind; } });
  for (const message of chat.messages) console.log(message.channel, message.attachments);
  off();
  detach();
  provider.events.subscribe({ resourceId: project.id, predicate: e => e.name.startsWith("project.") },
    e => console.log(e.relatedId))();
  chat.ask("test").addHook({ before(_, ctx) { return { ...ctx, prompt: "changed" }; } });
  const audio = await provider.audio.openStream({}, { delivery: "callback", onEvent(ev) { console.log(ev.text); } });
  await audio.cancel();
  const local: Response | null = chat.responses.find("reply", { startsWith: true, last: true });
  const match: Chat | null = await provider.chats.find("item", { endsWith: true, single: true });
  void [local, match];
  const original: Promise<Response> = chat.send("old");
  const op = chat.ask("new").addHook({ onEvent(ev) { console.log(ev.kind); } });
  const stage: StreamEvent | null = await op.waitFor(StreamEventKind.OutputDelta, { timeoutMs: 100 });
  for await (const item of op) console.log(item.text);
  const response = await op.wait();
  for (const part of response.parts) if (part.type === "tool") console.log(part.event);
  const scoped: Chat[] = await project.chats.all({ limit: 5 });
  const report = await provider.research.start("fixture");
  await provider.research.wait(report, { intervalMs: 10 });
  for (const file of response.artifactDetails) if (file.content) file.readBytes();
  const merged: Chat[] = await provider.chats.allWithProjects({ limit: 5, concurrency: 2 });
  const first: Project | null = await provider.projects.first();
  // @ts-expect-error Invalid numeric event offset
  await op.waitFor(1, { after: "bad" });
  return { stage, original, scoped, first, merged };
}

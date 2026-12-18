import test from "node:test";
import assert from "node:assert/strict";
import wp from "../webaiprovider/index.js";

const event = (kind, partId, text) => ({ kind, partId, text });

test("multipart replacement preserves order, channels and event history", () => {
  const events = [
    event(5, "a", ""), event(6, "b", "old"), event(6, "a", "one"), event(2, "b", "reason"),
    event(7, "b", "two"), event(8, "b", "duplicate"), event(8, "c", "three"), event(17, "", "done"),
  ];
  const response = wp.Response.fromEvents(events, null, wp.StreamEventKind);
  assert.equal(response.text, "one\ntwo\nthree");
  assert.equal(response.thinking, "reason");
  assert.equal(response.events, events);
  const single = [event(6, "", "a"), event(7, "", "b"), event(6, "", "c")];
  assert.equal(wp.Response.fromEvents(single, null, wp.StreamEventKind).text, "bc");
});

function mock(sendStream) {
  return new wp.WebAIProvider({ chats: { sendStream }, close: async () => {}, provider: () => "fake" });
}

test("shared send, stage waiting, observer cancellation, replay and draft lifetime", async () => {
  let count = 0;
  let resume;
  const provider = mock(async (prompt, emit, options) => {
    ++count;
    assert.equal(options.chatId, "chat");
    emit(event(6, "", prompt));
    await new Promise((resolve) => { resume = resolve; });
    emit(event(6, "", "!"));
    return { totalMs: 2 };
  });
  const chat = provider.chats.chat("chat");
  const op = chat.ask("hello");
  assert.equal(count, 0);
  await assert.rejects(op.waitFor(6, { timeoutMs: NaN }), RangeError);
  assert.equal(count, 0);
  assert.equal((await op.waitFor(6)).text, "hello");
  const it = op.stream();
  assert.equal((await it.next()).value.text, "hello");
  await it.return();
  const observer = new AbortController();
  const pending = op.waitFor(7, { signal: observer.signal });
  observer.abort();
  await assert.rejects(pending, wp.OperationCancelledError);
  const result = op.start();
  assert.equal(result, op.wait());
  resume();
  const response = await result;
  op.cancel();
  assert.equal(op.state, wp.OperationState.Completed);
  assert.equal(op.message.response, response);
  assert.equal(response.text, "hello!");
  assert.equal(await op.waitFor(7), null);
  assert.deepEqual(chat.responses.list(), [response]);
  assert.throws(() => chat.responses.delete(op.message));
  const draft = chat.ask("discard");
  assert.ok(chat.responses.delete(draft.message));
  await assert.rejects(draft.start(), wp.OperationCancelledError);
  assert.equal(count, 1);
});

test("close, abort and errors settle every consumer exactly once", async () => {
  let count = 0;
  const provider = mock((_, emit, { signal }) => new Promise((resolve) => {
    count++;
    signal.addEventListener("abort", resolve, { once: true });
  }));
  const ctrl = new AbortController();
  ctrl.abort();
  await assert.rejects(provider.chats.ask("skip", { signal: ctrl.signal }).wait(), wp.OperationCancelledError);
  const op = provider.chats.ask("pending");
  const result = op.wait();
  const eventWait = op.waitFor(6);
  await provider.close();
  await assert.rejects(result, wp.OperationCancelledError);
  await assert.rejects(eventWait, wp.OperationCancelledError);
  assert.equal(count, 1);
  const failure = new wp.RateLimited("slow down", { retryAfterMs: 41 });
  const failed = mock(async (_, emit) => {
    emit(event(6, "", "partial"));
    throw failure;
  }).chats.ask("fail");
  const it = failed.stream();
  assert.equal((await it.next()).value.text, "partial");
  await assert.rejects(it.next(), (e) => e === failure);
  await assert.rejects(failed.start(), (e) => e === failure);
  assert.equal(failed.state, wp.OperationState.Failed);
});

test("bounded resource queries stop early, reject repeated cursors and preserve page access", async () => {
  const calls = [];
  const provider = new wp.WebAIProvider({ chats: {
    listPage: async (cursor, limit) => {
      calls.push([cursor, limit]);
      return JSON.stringify({ items: [{ id: cursor || "a", title: cursor ? "Beta" : "Alpha" }], next_cursor: "b" });
    },
  }});
  assert.deepEqual(await provider.chats.all({ limit: 0 }), []);
  assert.equal((await provider.chats.first()).id, "a");
  assert.equal(calls.length, 1);
  assert.equal((await provider.chats.find("BETA")).id, "b");
  await assert.rejects(provider.chats.single(), wp.AmbiguousMatchError);
  assert.equal((await provider.chats.list()).nextCursor, "b");
  await assert.rejects(provider.chats.all(), { code: "invalid_cursor" });
  await assert.rejects(provider.chats.all({ pageSize: 0 }), RangeError);
});

test("history follows one branch and binds edits, retries and project sends", async () => {
  const calls = [];
  const provider = mock(async (text, emit, opts) => {
    calls.push([opts.chatId, opts.projectId, opts.action, opts.targetMessageId, text]);
    emit({ ...event(6, "r", "ok"), metadataJson: '{"message_id":"out","user_message_id":"in"}' });
  });
  provider.client.chats.get = async () => JSON.stringify({ id: "c", current_node: "b", mapping: {
    b: { parent: "a", message: { id: "r", author: { role: "assistant" }, content: { parts: ["yes"] } } },
    a: { parent: "b", message: { id: "u", author: { role: "user" }, content: { parts: ["hi"] } } },
    other: { message: { id: "hidden", author: { role: "assistant" } } },
  } });
  provider.client.projects = {
    get: async () => '{"id":"project","name":"One"}',
    listChats: async (id) => JSON.stringify({ items: [{ id: "c", project_id: id }] }),
    update: async (id, name, instructions) => JSON.stringify({ id, name, instructions }),
    listAttachments: async () => '[{"id":"file","name":"x"}]',
  };
  const chat = await provider.chats.get("c");
  const [user, reply] = chat.messages;
  assert.deepEqual(chat.messages.map((m) => m.text), ["hi", "yes"]);
  const edit = user.edit("new");
  assert.equal((await edit.wait()).messageId, "out");
  assert.equal(edit.message.id, "in");
  await reply.retry().wait();
  assert.equal(chat.responses.list().length, 2);
  chat.responses.clear();
  assert.equal(chat.responses.list().length, 0);
  const project = await provider.projects.get("project");
  assert.equal((await project.chats.first()).projectId, "project");
  assert.equal((await project.rename("Two")).name, "Two");
  assert.equal((await project.setInstructions("brief")).instructions, "brief");
  assert.equal((await project.attachments.list())[0].id, "file");
  await project.ask("start").wait();
  assert.deepEqual(calls, [
    ["c", undefined, 1, "u", "new"], ["c", undefined, 2, "r", ""],
    ["", "project", undefined, undefined, "start"],
  ]);
  provider.client.chats.get = async () => '{"id":"c","messages":[{"uuid":"x","sender":"human","content":[{"text":"abc"}]}]}';
  assert.equal((await chat.responses.history())[0].text, "abc");
});

test("parts, follow-up IDs, terminal failure and pre-aborted waiters", async () => {
  const calls = [];
  const provider = mock(async (_, emit, options) => {
    calls.push(options);
    emit(event(5, "first", "begin"));
    emit(event(16, "tool", "lookup"));
    emit(event(2, "first", "thought"));
    emit({ ...event(9, "", ""), metadataJson: '{"message_id":"reply","user_message_id":"prompt"}' });
  });
  provider.client.chats.branch = async (chat, id) => JSON.stringify({ id: chat + "-" + id });
  const op = provider.chats.chat("c").ask("new");
  const first = await op.wait();
  assert.equal(first.text, "begin");
  assert.deepEqual(first.parts.map((p) => p.type), ["text", "tool", "thinking"]);
  assert.equal((await first.branch()).id, "c-reply");
  await first.retry().wait();
  await op.message.retry().wait();
  await op.message.edit("edited").wait();
  assert.deepEqual(calls.slice(1).map((o) => o.targetMessageId), ["reply", "reply", "prompt"]);
  const failed = mock(async (_, emit) => {
    emit({ ...event(17, "", "no"), operationState: wp.OperationState.Failed });
  }).chats.ask("fail");
  const observer = new AbortController();
  observer.abort();
  await assert.rejects(failed.waitFor(6, { signal: observer.signal }), wp.OperationCancelledError);
  assert.equal(failed.state, wp.OperationState.Pending);
  await assert.rejects(failed.wait(), wp.StreamError);
  assert.equal(failed.state, wp.OperationState.Failed);
});

test("only explicit conversation IDs can bind follow-up operations", async () => {
  const calls = [];
  const provider = mock(async (prompt, emit, options) => {
    calls.push(options.chatId);
    emit({ ...event(12, "", "source"), metadataJson: '{"id":"file-id"}' });
    if (prompt === "bound") {
      emit({ ...event(9, "", ""), metadataJson: '{"conversation_id":"chat","message_id":"r","user_message_id":"u"}' });
    }
  });
  const detached = await provider.chats.ask("unbound").wait();
  assert.equal(detached.chat, null);
  assert.throws(() => detached.retry(), wp.UnsupportedOperationError);
  const op = provider.chats.ask("bound");
  const response = await op.wait();
  assert.equal(response.chat.id, "chat");
  await op.message.edit("edit").wait();
  await response.retry().wait();
  assert.deepEqual(calls, ["", "", "chat", "chat"]);
});

test("ordered async hooks, reentrancy and isolated lifecycle failures", async () => {
  const seen = [];
  let sends = 0;
  const provider = mock(async (_, emit) => {
    sends++;
    emit(event(6, "a", "one"));
    emit(event(6, "a", "two"));
  });
  const op = provider.chats.ask("x").addHook({
    async before() {
      await assert.rejects(op.wait(), /inside an operation hook/);
      seen.push("before");
    },
    async onEvent(ev) { await Promise.resolve(); seen.push(ev.text); },
    onSuccess(response) { seen.push(response.text); throw Error("observer"); },
    onFinally() { seen.push("finally"); },
  });
  const response = await op.wait();
  assert.equal(response, await op.start());
  assert.equal(op.hookErrors.length, 1);
  assert.deepEqual(seen, ["before", "one", "two", "onetwo", "finally"]);
  const veto = provider.chats.ask("stop").addHook({
    before() { throw Error("veto"); },
    onError(e) { seen.push(e.message); },
    onFinally() { seen.push("settled"); },
  });
  await assert.rejects(veto.wait(), /veto/);
  assert.deepEqual(seen.slice(-2), ["veto", "settled"]);
  assert.equal(sends, 1);
});

test("stage deadline leaves the send usable and provider close cancels preparation", async () => {
  let release;
  let sends = 0;
  const provider = mock(async (_, emit) => {
    sends++;
    await new Promise((resolve) => { release = resolve; });
    emit(event(6, "", "ok"));
  });
  const op = provider.chats.ask("wait");
  await assert.rejects(op.waitFor(6, { timeoutMs: 1 }), { name: "TimeoutError" });
  release();
  assert.equal((await op.wait()).text, "ok");
  const stages = [];
  const pending = provider.chats.ask("pending").addHook({
    async before() { await provider.close(); },
    onCancelled() { stages.push("cancelled"); },
    onFinally() { stages.push("finally"); },
  });
  await assert.rejects(pending.wait(), wp.OperationCancelledError);
  assert.equal(sends, 1);
  assert.deepEqual(stages, ["cancelled", "finally"]);
});

test("project aggregation paginates, enriches duplicates, drains siblings and honors cancellation", async () => {
  const provider = mock();
  const calls = [];
  let active = 0, peak = 0;
  provider.client.chats.listPage = async () => '{"items":[{"id":"a"},{"id":"shared","title":"top"}]}';
  provider.client.projects = {
    listPage: async (cursor) => JSON.stringify(cursor ? { projects: [{id:"q"}] }
      : { items: [{id:"p"}], next_cursor: "more" }),
    listChats: async (id, cursor) => {
      calls.push([id, cursor]);
      peak = Math.max(peak, ++active);
      await new Promise((resolve) => setImmediate(resolve));
      active--;
      return JSON.stringify(cursor ? { items: [{id:id+"2"}] } :
        { items: [{id:"shared", title:id}, {id:id+"1"}, {id:id+"1"}], next_cursor:"next" });
    },
  };
  assert.deepEqual(await provider.chats.allWithProjects({ limit:0 }), []);
  const chats = await provider.chats.allWithProjects();
  assert.deepEqual(chats.map((c) => c.id), ["a","shared","p1","p2","q1","q2"]);
  assert.equal(chats[1].projectId, "p");
  assert.equal(chats[1].title, "p");
  assert.equal(peak, 2);
  assert.equal(calls.length, 4);
  const ctrl = new AbortController();
  ctrl.abort();
  await assert.rejects(provider.chats.allWithProjects({ signal:ctrl.signal }), wp.OperationCancelledError);
  provider.client.projects.listChats = async (id) => {
    if (id === "p") throw Error("project failed");
    active++;
    await new Promise((resolve) => setImmediate(resolve));
    active--;
    return '{"items":[],"next_cursor":"loop"}';
  };
  await assert.rejects(provider.chats.allWithProjects(), /project failed/);
  assert.equal(active, 0);
  provider.client.projects.listChats = async () => '{"items":[],"next_cursor":"loop"}';
  await assert.rejects(provider.chats.allWithProjects(), { code:"invalid_cursor" });
});

test("inline and remote artifacts, normalized sources and no implicit download", async () => {
  const response = wp.Response.fromEvents([
    { kind: 13, metadataJson: '[{"name":"note","content":"✓"},"opaque"]' },
    { kind: 11, metadataJson: '{"sources":[{"title":"site","url":"https://example.test"}],"files":[{"content":""}]}' },
  ], null);
  const [note, remote, empty] = response.artifactDetails;
  assert.equal(note.readText(), "✓");
  assert.deepEqual(note.readBytes(), Buffer.from("✓"));
  assert.equal(empty.readText(), "");
  assert.throws(() => remote.readBytes(), wp.ContentError);
  assert.equal(response.artifacts.length, 1);
  assert.equal(response.sourceDetails[0].title, "site");
});

test("research wait stops for approval and does not poll beyond its deadline", async () => {
  const provider = mock();
  const starts = [];
  provider.client.research = {
    poll: async (id, options) => {
      starts.push([id, options.chatId]);
      return starts.length === 1 ? '{"status":2}' : '{"status":"waiting_for_approval"}';
    },
  };
  const session = { sessionId:"s", chatId:"c", status:"running" };
  const pending = await provider.research.wait(session, { intervalMs:1 });
  assert.equal(pending.status,"waiting_for_approval");
  assert.equal(await provider.research.wait(pending), pending);
  await assert.rejects(provider.research.wait(session,{ timeoutMs:0 }), {name:"TimeoutError"});
  const ctrl = new AbortController();
  ctrl.abort();
  await assert.rejects(provider.research.wait(session, { signal:ctrl.signal }),wp.OperationCancelledError);
  assert.deepEqual(starts,[["s","c"],["s","c"]]);
  provider.client.research.poll = async () => '{"session_id":"other","status":"completed"}';
  await assert.rejects(provider.research.wait(session), /session ID changed/);
});

test("stream queue releases on early return and drains in order before reporting failure", async () => {
  const { streamEvents } = await import("../webaiprovider/stream.js");
  let finish;
  const it = streamEvents(async (emit) => {
    emit(1);
    await new Promise((resolve) => { finish = resolve; });
  }, () => finish());
  assert.equal((await it.next()).value, 1);
  await it.return();
  const failure = Error("late");
  const received = [];
  await assert.rejects(async () => {
    for await (const item of streamEvents(async (emit) => {
      for (let i = 0; i < 500; i++) emit(i);
      throw failure;
    }, () => {})) received.push(item);
  }, (err) => err === failure);
  assert.deepEqual(received, Array.from({length:500}, (_,i) => i));
});

test("cancel detaches a stalled before hook without sending", { timeout: 1500 }, async () => {
  let entered;
  const ready = new Promise((resolve) => { entered = resolve; });
  const seen = [];
  const op = mock(async () => seen.push("unexpected")).chats.ask("stop").addHook({
    before() { entered(); return new Promise(() => {}); },
    onCancelled() { seen.push("cancelled"); },
    onFinally() { seen.push("finally"); },
  });
  const result = op.wait();
  await ready;
  op.cancel();
  await assert.rejects(result, wp.OperationCancelledError);
  assert.deepEqual(seen, ["cancelled", "finally"]);
});

test("partial research events keep plan IDs and stalled requests obey deadlines", async () => {
  const response = wp.Response.fromEvents([
    { kind: 14, metadataJson: '{"session_id":"s","conversation_id":"c","plan":{"title":"Plan"}}' },
    { kind: 15, metadataJson: '{"progress":0.5}', researchStatus: 2 },
  ], null);
  const session = response.research;
  assert.equal(session.sessionId, "s");
  assert.equal(session.chatId, "c");
  assert.equal(session.plan.title, "Plan");
  const provider = mock();
  let signal;
  provider.client.research = { poll: (_, options) => {
    signal = options.signal;
    return new Promise(() => {});
  }};
  await assert.rejects(provider.research.wait(session, {timeoutMs:5}), {name:"TimeoutError"});
  assert.equal(signal.aborted, true);
});

test("existing send, edit and retry keep immediate dispatch and typed response results", async () => {
  const sent = [];
  const provider = mock(async (prompt, emit, options) => {
    sent.push([prompt, options.chatId, options.action, options.targetMessageId]);
    emit(event(6, "1", "one"));
    emit(event(6, "2", "old"));
    emit(event(7, "2", "two"));
    return { totalMs: 11 };
  });
  const chat = provider.chats.chat("c");
  const sentNow = chat.send("prompt");
  assert.equal(sent.length, 1);
  const response = await sentNow;
  assert.equal(response.text, "one\ntwo");
  assert.equal(response.timing.totalMs, 11);
  assert.equal(response.events.length, 3);
  assert.ok(await chat.edit("u", "edit") instanceof wp.Response);
  assert.ok(await chat.retry("r") instanceof wp.Response);
  assert.deepEqual(sent, [["prompt","c",undefined,undefined], ["edit","c",1,"u"], ["","c",2,"r"]]);
  provider.client.hasCapability = () => false;
  provider.client.chats.listPage = async () => '[{"id":"plain"}]';
  assert.equal((await provider.chats.allWithProjects())[0].id, "plain");
});

test("native version, child cancellation and split frames", () => {
  assert.equal(wp.abiVersion(), 1 << 16);
  assert.equal(wp.versionString(), "3.2.0");
  const token = new wp.CancelToken();
  const child = token.child();
  token.cancel();
  assert.equal(child.isCancelled(), true);
  const decoder = new wp.SseDecoder();
  assert.deepEqual(decoder.feed(Buffer.from("data: hel"), false), []);
  assert.equal(decoder.feed(Buffer.from("lo\n\n"), true)[0].data, "hello");
});

test("provider, chat and operation hooks share the prepared request and named events", async () => {
  const seen = [];
  const provider = mock(async (text, emit, options) => {
    seen.push([text, options.model, options.effort]);
    emit(event(6, "", text));
  });
  provider.on("output.delta", ev => seen.push(ev.text));
  const chat = provider.chats.chat("thread");
  const unsubscribe = provider.addHook({ before(_, ctx) {
    ctx.prompt += "!";
    ctx.model = "edited";
    ctx.metadata.step = 1;
  } });
  chat.addHook({ before(_, ctx) { ctx.effort = "high"; ctx.metadata.step++; } });
  const op = chat.ask("hello").addHook({ onSuccess(_, ctx) { seen.push(ctx.metadata.step); } });
  unsubscribe();
  assert.equal((await op.wait()).text, "hello!");
  assert.equal(op.message.text, "hello!");
  assert.deepEqual(seen, [["hello!", "edited", "high"], "hello!", 2]);
  assert.equal((await chat.ask("second").wait()).text, "second");
});

test("array turns, analysis, fallback ID and flat file metadata through chats.get", async () => {
  const provider = mock();
  const candidate = ["rc_1", ["Reply text"]];
  candidate[37] = [[" thought "]];
  provider.client.chats.get = async () => JSON.stringify([[[["c_1", "r_1"], null, [["Prompt text"]], [[candidate]]]]]);
  const chat = await provider.chats.get("c_1");
  assert.equal(chat.id, "c_1");
  assert.deepEqual(chat.messages.map(m => [m.id, m.text, m.channel]), [
    ["r_1:user","Prompt text",null], ["r_1:model:thoughts","thought","analysis"], ["r_1:model","Reply text","final"],
  ]);
  provider.client.chats.get = async () => '{"messages":[{"id":12,"files":[{"file_id":"f","file_type":"text/plain"}]}]}';
  const [m] = await chat.responses.history();
  assert.equal(m.id, "12");
  assert.equal(m.attachments[0].mimeType, "text/plain");
});

test("nested sources and split Markdown references deduplicate without fetching", () => {
  const response = wp.Response.fromEvents([
    { kind: 11, metadataJson: JSON.stringify({ metadata: { citations: [
      { web: { uri: "https://example.test", title: "Example", cited: false } },
      { file_id: "f" }, { url: "https://user@example.test" },
    ] }, files: [{ title: "Picture", width: 80, height: 60, media_type: "image/jpeg" }] }) },
    event(6, "", "[note](sandbox:/mnt/"), event(6, "", "data/n.md) [dup](https://example.test) [web](https://site.test)"),
  ], null);
  const [image, note] = response.artifactDetails;
  assert.deepEqual([image.title, image.width, image.height, image.mimeType], ["Picture",80,60,"image/jpeg"]);
  assert.equal(note.downloadUrl, "sandbox:/mnt/data/n.md");
  assert.deepEqual(response.sourceDetails.map(s => s.fileId || s.url), ["https://example.test", "f", "https://site.test"]);
  assert.equal(response.sourceDetails[0].cited, false);
});

test("row pages, cursor, project metadata and stable resource IDs", async () => {
  const provider = mock();
  provider.client.chats.listPage = async cursor => cursor
    ? '[[null, [["c_456", "Nested Gem"]]]]' : '[null, "next-cur", [["c_123", "Gemini Chat"]]]';
  assert.deepEqual((await provider.chats.all()).map(chat => chat.id), ["c_123", "c_456"]);
  const raw = JSON.stringify({ gizmo: { id: "p", display: { name: "Project" } },
    docs: [{ uuid: "doc" }], files: [{ uuid: "doc" }, { assetId: "asset", path: "/local" }] });
  provider.client.projects = { get: async () => raw, listAttachments: async () => raw };
  const p = await provider.projects.get("p");
  assert.equal((await p.refresh()).name, "Project");
  assert.deepEqual(p.resources.map(item => item.id), ["doc", "asset"]);
  assert.deepEqual(await p.attachments.list(), p.resources);
});

test("scoped project subscriptions observe successful mutations and isolate failures", async () => {
  const api = mock();
  api.client.projects = {
    create: async () => '{"id":"p"}',
    update: async () => '{"id":"p","name":"next"}',
    delete: async () => { throw new Error("denied"); },
    uploadAttachment: async () => '{"file_id":"doc"}',
    deleteAttachment: async () => {},
  };
  const seen = [], errors = [];
  const off = api.events.subscribe({ resourceId: "p", predicate: e => e.name.startsWith("project.") },
    e => seen.push([e.name, e.relatedId]));
  api.events.subscribe({ name: "project.created", onError: e => errors.push(e.message) },
    () => { throw new Error("observer"); });
  const project = await api.projects.create("notes");
  await project.rename("next");
  await project.attachments.upload("n", Buffer.of(1));
  await project.attachments.delete("doc");
  await assert.rejects(project.delete(), /denied/);
  api.events.publish("project.created", "other");
  off();
  api.events.publish("project.deleted", "p");
  assert.deepEqual(errors, ["observer", "observer"]);
  assert.deepEqual(seen, [["project.created", null], ["project.updated", null],
    ["project.attachment.added", "doc"], ["project.attachment.removed", "doc"]]);
});

test("replacement preparation keeps routing and delivers one terminal event", async () => {
  const api = mock(async (text, emit, options) => {
    assert.equal(options.chatId, "c");
    assert.equal(options.model, "chosen");
    emit(event(6, "part", text));
  });
  const seen = [];
  api.events.subscribe({ resourceId: "c" }, e => seen.push(e.name));
  const op = api.chats.chat("c").ask("old")
    .addHook({ async before(_, ctx) { return { ...ctx, prompt: "new", model: "chosen", resourceId: "other" }; } })
    .addHook({ before(_, ctx) { ctx.prompt += "!"; } });
  assert.equal((await op.wait()).text, "new!");
  await op.wait();
  assert.deepEqual(seen, ["chat.send.started", "output.delta", "chat.send.completed"]);
});

test("generic file references preserve owner, type, byte count and validated URLs", () => {
  const response = wp.Response.fromEvents([{ kind: 11, metadataJson: '{"id":"m","role":"assistant","metadata":{"output_files":[{"metadata":{"native":{"remote_url":"https://files.test/report%20one.txt?x=1","content_type":"text/plain","size":10}}},{"url":"https://files.test/report%20one.txt?x=1"},{"url":"https://user@files.test/no"},{"url":"file:///ignored"},{"url":"https://files.test/unknown","mime_type":"bad","size":-2}]}}' }], null);
  const links = response.fileReferences;
  assert.equal(links.length, 2);
  assert.deepEqual(links[0], { messageId: "m", url: "https://files.test/report%20one.txt?x=1",
    name: "report one.txt", mediaType: "text/plain", sizeBytes: 10 });
  assert.equal(links[1].mediaType, null);
  assert.equal(links[1].sizeBytes, null);
});

test("direct sends report terminal state and do not leak another resource's events", async () => {
  const api = mock(async (_, emit) => emit({
    kind: wp.StreamEventKind.StatusTerminal, operationState: wp.OperationState.Cancelled,
  }));
  const names = [];
  api.events.subscribe({ resourceId: "scoped" }, e => names.push(e.name));
  await api.chats.send("ignored", { chatId: "elsewhere" });
  await api.chats.send("seen", { chatId: "scoped" });
  assert.deepEqual(names, ["chat.send.started", "status.terminal", "chat.send.cancelled"]);
});

test("metadata precedes inline links, skips code and preserves balanced destinations", () => {
  const text = "`[code](https://hidden.test)` \\[escaped](https://hidden.test)\n~~~markdown\n[fenced](https://hidden.test)\n~~~\n```\n[hidden](sandbox:/mnt/data/no)\n```\n[duplicate](https://a.test/x) [A [B] ç](https://site.test/a_(b) \"title\")\n[x\\]y](<https://site.test/b\\(2\\)> 'hint') ![Şekil](sandbox:/mnt/data/g(1).png)\n[](sandbox:/mnt/data/%C3%A7%20a.txt?ref=1) [dup](sandbox:/mnt/data/g(1).png)\n[skip](sandbox:/mnt/data/%2e%2e/no) [no](sandbox:/mnt/data/%00abc)\n[bad](https://user@site.test) [bad](file:///ignored) [bad](https://broken.test/(open)\n[end](https://end.test)";
  const info = { ...event(11, "", ""), metadataJson: JSON.stringify({
    "sources": [
      {
        "url": "https://other.test"
      },
      {
        "file_id": "local",
        "name": "second",
        "filename": "first"
      }
    ],
    "citations": [
      {
        "web": {
          "uri": "https://a.test/x",
          "title": "  A\u0000B  \n  X "
        }
      }
    ],
    "search_result_groups": [
      {
        "entries": [
          {
            "href": "https://g.test"
          }
        ]
      }
    ],
    "metadata": {
      "native": {
        "sources": [
          {
            "url": "https://nested.test"
          }
        ]
      },
      "groundingMetadata": {
        "groundingChunks": [
          {
            "web": {
              "uri": "https://chunk.test"
            }
          }
        ]
      }
    },
    "grounding_chunks": [
      {
        "web": {
          "uri": "https://last.test"
        }
      }
    ],
    "text": {
      "files": [
        {
          "url": "https://f.test/n",
          "name": " X\u0000Y ",
          "size_bytes": null,
          "size": 9
        }
      ]
    }
  }) };
  const response = wp.Response.fromEvents([
    event(6, "", "[obsolete](https://old.test)"), event(7, "", text.slice(0, 181)),
    event(6, "", text.slice(181)), info,
  ]);
  const sources = response.sourceDetails;
  assert.deepEqual(sources.map(v => v.fileId || v.url), ["https://a.test/x","https://other.test","local","https://g.test","https://nested.test","https://chunk.test","https://last.test","https://site.test/a_(b)","https://site.test/b(2)","https://end.test"]);
  assert.deepEqual([0, 2, 7, 8].map(i => sources[i].title), ["AB X", "first", "A [B] ç", "x]y"]);
  assert.deepEqual(response.artifactDetails.map(v => v.name), ["Şekil", "ç a.txt"]);
  assert.deepEqual(response.fileReferences.map(v => [v.name, v.sizeBytes]), [["XY", null]]);
});

test("bounded Markdown scan truncates Unicode labels by character and caps unique results", () => {
  const text = "[" + "😊".repeat(201) + "](https://site.test/0) " +
    Array.from({ length: 150 }, (_, i) => "[x](https://site.test/" + i + ")").join("");
  const sources = wp.Response.fromEvents([event(6, "", text)]).sourceDetails;
  assert.equal(sources.length, 128);
  assert.equal(sources[0].title, "😊".repeat(200));
  assert.equal(sources.at(-1).url, "https://site.test/127");
});

test("completed response queries stay local, ordered and unambiguous", async () => {
  let calls = 0;
  const provider = mock(async (prompt, emit) => {
    ++calls;
    emit({ ...event(6, "", prompt), metadataJson: JSON.stringify({ message_id: "m" + calls }) });
  });
  const chat = provider.chats.chat("fixture");
  const replies = chat.responses;
  assert.equal(replies.first(), null);
  const a = await chat.ask("Alpha one").wait();
  const b = await chat.ask("Alpha two").wait();
  assert.equal(replies.get("m1"), a);
  assert.equal(replies.last(), b);
  assert.equal(replies.find("ALPHA", { startsWith: true, last: true }), b);
  assert.equal(replies.find("m1", { exact: true, single: true }), a);
  assert.deepEqual(replies.search("ONE", { endsWith: true }), [a]);
  assert.equal(replies.single(r => r.text.endsWith("two")), b);
  assert.throws(() => replies.find("alpha", { single: true }), wp.AmbiguousMatchError);
  assert.throws(() => replies.search("", { exact: true, endsWith: true }), TypeError);
  assert.deepEqual(replies.list({ limit: 0 }), []);
  assert.throws(() => replies.list({ limit: -1 }), RangeError);
  replies.clear();
  assert.equal(replies.get("m1"), null);
  assert.equal(calls, 2);
});

test("collection search flags work across pages and reject invalid combinations before reading", async () => {
  let calls = 0;
  const provider = new wp.WebAIProvider({ chats: { listPage: async cursor => {
    ++calls;
    return JSON.stringify({ items: [{ id: cursor || "id1", title: cursor ? "Alpha end" : "Alpha" }],
      next_cursor: cursor ? null : "id2" });
  } } });
  await assert.rejects(provider.chats.find("x", { exact: true, startsWith: true }), TypeError);
  assert.equal(calls, 0);
  assert.equal((await provider.chats.find("alpha", { startsWith: true, last: true })).id, "id2");
  await assert.rejects(provider.chats.find("alpha", { single: true }), wp.AmbiguousMatchError);
  assert.deepEqual((await provider.chats.search("END", { endsWith: true })).map(c => c.id), ["id2"]);
});

test("damaged destinations never hide later valid links", () => {
  const text = "[a](https://[broken/a) [b](http://bad.test:99999) [c](https://site.test/abc \"oops) " +
    "[d](sandbox:/mnt/data/%ZZ) [ok](https://[::1]:8443/doc)";
  const r = wp.Response.fromEvents([event(6, "", text)]);
  assert.deepEqual(r.sourceDetails.map(s => s.url), ["https://[::1]:8443/doc"]);
  assert.deepEqual(r.artifactDetails, []);
});

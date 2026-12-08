const assert = require("node:assert/strict");
const { execFileSync, spawn } = require("node:child_process");
const { existsSync } = require("node:fs");
const { join } = require("node:path");
const { createInterface } = require("node:readline");

const binary = join(__dirname, "..", "..", "..", "plugins", "screen-annotator", "bin", "screen-annotator.exe");
const fixtureTitle = process.argv[2];
const secondTitle = process.argv[3];

async function main() {
  assert.ok(existsSync(binary), "The packaged MCP executable has not been built");
  const server = spawn(binary, { stdio: ["pipe", "pipe", "inherit"], windowsHide: true });
  const output = createInterface({ input: server.stdout })[Symbol.asyncIterator]();
  const exited = new Promise((resolve, reject) => {
    server.once("error", reject);
    server.once("exit", resolve);
  });
  const timeout = setTimeout(() => server.kill(), fixtureTitle ? 45000 : 15000);
  let id = 0;

  async function request(method, params = {}) {
    server.stdin.write(JSON.stringify({ jsonrpc: "2.0", id: ++id, method, params }) + "\n");
    const { value } = await output.next();
    assert.ok(value, "MCP server exited without responding");
    const message = JSON.parse(value);
    assert.equal(message.id, id);
    assert.equal(message.jsonrpc, "2.0");
    assert.ok(message.result, JSON.stringify(message.error));
    return message.result;
  }

  function call(name, args = {}) {
    return request("tools/call", { name, arguments: args });
  }

  function verifyDesktop(...args) {
    if (!fixtureTitle || !process.env.SCREEN_ANNOTATOR_VERIFY_SCRIPT) return;
    execFileSync("powershell.exe", [
      "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", process.env.SCREEN_ANNOTATOR_VERIFY_SCRIPT, ...args,
    ], { stdio: "inherit", windowsHide: true, env: { ...process.env, SCREEN_ANNOTATOR_SERVER: String(server.pid) } });
  }

  async function inspect(app) {
    const seen = await call("inspect_window", { app });
    assert.ok(!seen.isError, JSON.stringify(seen.content));
    return { frame: JSON.parse(seen.content[0].text), image: Buffer.from(seen.content[1].data, "base64") };
  }

  async function annotate(args) {
    const result = await call("annotate", args);
    assert.equal(result.content[0].text, "ok");
  }

  try {
    const hello = await request("initialize", {
      protocolVersion: "2025-11-25",
      capabilities: {},
      clientInfo: { name: "screen-annotator-smoke", version: "1" },
    });
    assert.equal(hello.protocolVersion, "2025-11-25");
    server.stdin.write('{"jsonrpc":"2.0","method":"notifications/initialized"}\n');

    const catalog = await request("tools/list");
    assert.deepEqual(catalog.tools.map(tool => tool.name), ["inspect_window", "annotate", "clear"]);
    assert.equal(catalog.tools[1].inputSchema.properties.append?.type, "boolean");
    assert.deepEqual(catalog.tools[1].inputSchema.properties.shape?.enum, ["ellipse", "rectangle", "arrow"]);
    assert.ok(!catalog.tools[1].inputSchema.required.includes("comment"), "comment is optional");
    assert.equal((await call("inspect_window", { app: " " })).isError, true);
    assert.equal((await call("inspect_window", { app: "__screen_annotator_missing_79912__" })).isError, true);
    const stale = await call("annotate", { frame_id: "stale", box: [0, 0, 20, 20], comment: "저장" });
    assert.equal(stale.isError, true);

    if (fixtureTitle) {
      const { frame, image: png } = await inspect(fixtureTitle);
      assert.equal(png.subarray(1, 4).toString(), "PNG");
      assert.equal(png.readUInt32BE(16), frame.width);
      assert.equal(png.readUInt32BE(20), frame.height);
      const note = { frame_id: frame.frame_id, box: [36, 50, 120, 35], comment: "여기에서 저장" };
      const unlabelled = { frame_id: frame.frame_id, box: note.box };
      assert.equal((await call("annotate", { ...unlabelled, comment: null })).isError, true);
      await annotate(unlabelled);
      await annotate({ ...unlabelled, comment: "", append: true });
      await annotate({ ...unlabelled, comment: " \t ", append: true });
      verifyDesktop("-ExpectedMarks", "1");
      verifyDesktop("-Dismiss");

      const sameWindow = { ...note, box: [170, 50, 90, 35], comment: "다음 위치", append: true };
      assert.equal((await call("annotate", { ...note, box: [frame.width, 0, 10, 10] })).isError, true);
      assert.equal((await call("annotate", { ...note, append: "true" })).isError, true);

      const rectangle = { frame_id: frame.frame_id, shape: "rectangle", box: [48, 55, 120, 42] };
      const pointer = { frame_id: frame.frame_id, shape: "arrow", to: [180, 70], comment: "여기에서 선택" };
      const flow = { frame_id: frame.frame_id, shape: "arrow", from: [160, 130], to: [300, 130] };
      await annotate(rectangle);
      verifyDesktop("-VerifyPaint", "48,55");
      await annotate(pointer);
      verifyDesktop("-VerifyPaint", "180,90");
      await annotate(flow);
      verifyDesktop("-VerifyPaint", "230,130;290,125");
      await annotate({ ...rectangle, append: true });
      await annotate({ ...rectangle, shape: "ellipse", append: true });
      for (const invalid of [
        { ...unlabelled, shape: "triangle" },
        { ...unlabelled, shape: null },
        { frame_id: frame.frame_id, shape: "rectangle" },
        { frame_id: frame.frame_id, shape: "arrow", from: flow.from },
        { ...pointer, to: [frame.width, 70] },
        { ...pointer, box: note.box },
        { ...pointer, from: [180, 70] },
        { ...pointer, from: [12.5, 20] },
        { ...rectangle, to: pointer.to },
      ]) {
        assert.equal((await call("annotate", invalid)).isError, true, JSON.stringify(invalid));
      }
      verifyDesktop("-ExpectedMarks", "3");

      const second = secondTitle && (await inspect(secondTitle)).frame;
      const otherWindow = second && { ...note, frame_id: second.frame_id, append: true };
      await annotate(note);
      await annotate(sameWindow);
      await annotate(sameWindow);
      verifyDesktop("-ExpectedMarks", "2");
      if (otherWindow) {
        await annotate(otherWindow);
        verifyDesktop("-ExpectedMarks", "3");
      }
      verifyDesktop("-Dismiss");

      await annotate(note);
      await annotate(sameWindow);
      if (otherWindow) await annotate(otherWindow);
      assert.equal((await call("clear")).content[0].text, "ok");
      verifyDesktop("-VerifyCleared");

      await annotate(note);
      await annotate(sameWindow);
      if (otherWindow) await annotate(otherWindow);
      verifyDesktop("-ResizeFixture", "-ExpectedMarks", otherWindow ? "1" : "0");
      if (process.env.SCREEN_ANNOTATOR_VERIFY_SCRIPT) {
        assert.equal((await call("annotate", note)).isError, true);
      }
      note.frame_id = (await inspect(fixtureTitle)).frame.frame_id;
      if (otherWindow) await annotate(otherWindow);
      await annotate(note);
      verifyDesktop("-ExpectedMarks", "1");
      verifyDesktop("-Verify");
    }

    assert.equal((await call("clear")).content[0].text, "ok");
    verifyDesktop("-VerifyCleared");
    server.stdin.end();
    assert.equal(await exited, 0);
    console.log(fixtureTitle ? "Desktop MCP smoke test passed" : "MCP smoke test passed");
  } finally {
    clearTimeout(timeout);
    if (server.exitCode === null) server.kill();
  }
}

main().catch(error => {
  console.error(error);
  process.exitCode = 1;
});

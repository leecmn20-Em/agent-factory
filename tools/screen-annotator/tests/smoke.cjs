const assert = require("node:assert/strict");
const { execFileSync, spawn } = require("node:child_process");
const { existsSync } = require("node:fs");
const { join } = require("node:path");
const { createInterface } = require("node:readline");

const binary = join(__dirname, "..", "..", "..", "plugins", "screen-annotator", "bin", "screen-annotator.exe");
const fixtureTitle = process.argv[2];

async function main() {
  assert.ok(existsSync(binary), "The packaged MCP executable has not been built");
  const server = spawn(binary, { stdio: ["pipe", "pipe", "inherit"], windowsHide: true });
  const output = createInterface({ input: server.stdout })[Symbol.asyncIterator]();
  const exited = new Promise((resolve, reject) => {
    server.once("error", reject);
    server.once("exit", resolve);
  });
  const timeout = setTimeout(() => server.kill(), 15000);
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

  function verifyDesktop(mode) {
    if (!fixtureTitle || !process.env.SCREEN_ANNOTATOR_VERIFY_SCRIPT) return;
    execFileSync("powershell.exe", [
      "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", process.env.SCREEN_ANNOTATOR_VERIFY_SCRIPT, mode,
    ], { stdio: "inherit", windowsHide: true });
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
    assert.equal((await call("inspect_window", { app: " " })).isError, true);
    assert.equal((await call("inspect_window", { app: "__screen_annotator_missing_79912__" })).isError, true);
    const stale = await call("annotate", { frame_id: "stale", box: [0, 0, 20, 20], comment: "저장" });
    assert.equal(stale.isError, true);

    if (fixtureTitle) {
      const seen = await call("inspect_window", { app: fixtureTitle });
      assert.ok(!seen.isError, JSON.stringify(seen.content));
      const frame = JSON.parse(seen.content.find(item => item.type === "text").text);
      const png = Buffer.from(seen.content.find(item => item.type === "image").data, "base64");
      assert.equal(png.subarray(1, 4).toString(), "PNG");
      assert.equal(png.readUInt32BE(16), frame.width);
      assert.equal(png.readUInt32BE(20), frame.height);
      const note = { frame_id: frame.frame_id, box: [36, 50, 120, 35], comment: "여기에서 저장" };
      assert.equal((await call("annotate", { ...note, box: [frame.width, 0, 10, 10] })).isError, true);
      assert.equal((await call("annotate", note)).content[0].text, "ok");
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

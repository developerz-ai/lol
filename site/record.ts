// Records the run the landing page plays: one task, two workers, a pull request, the report.
// Usage: bun site/record.ts [--lol <path>]     writes site/run.json and the README's pictures of it
//                                              (site/demo-svg.ts); needs tmux, git, make, python3
//
// lol is the real binary in a real terminal (tmux), once wide and once as narrow as a phone. The
// model and GitHub are scripted, below: nothing leaves this machine and nothing is spent. Record
// again when lol's screen changes and for each release, look at the page, commit what it wrote.

import { chmodSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { writeDemos } from "./demo-svg";
import { bare, cut, type Recording, type Sample, type Screen } from "./run";

const ASK = "/goal add discount codes to the checkout";
const ROOT = join(import.meta.dir, "..");

type Call = [name: string, input: object, red?: "red"]; // red: this one fails, as the script wants
type Reply = { say?: string; calls?: Call[]; ms: number };

const TOTAL = "def total(prices):\n    return sum(prices)\n";
const TOTAL_TEST = "    def test_total(self):\n        self.assertEqual(total([1, 2]), 3)\n";
const FILES: Record<string, string> = {
  "checkout.py": TOTAL,
  "test_checkout.py": `import unittest\n\nfrom checkout import total\n\n\nclass Total(unittest.TestCase):\n${TOTAL_TEST}`,
  Makefile: "test:\n\tpython3 -m unittest -q\n",
  ".gitignore": "__pycache__/\n",
};

// Of the file that is there already, a worker replaces `was`; the others are new.
const WORK: Record<string, { file: string; was?: { code: string; test: string }; code: string; test: string }> = {
  CHECKOUT: {
    file: "checkout",
    was: { code: TOTAL, test: TOTAL_TEST },
    code: 'CODES = {"TEN": 10, "HALF": 50}\n\n\ndef total(prices, code=None):\n    if code is None:\n        return sum(prices)\n    if code not in CODES:\n        raise ValueError(f"unknown code {code}")\n    return sum(prices) * (100 - CODES[code]) / 100\n',
    test: `${TOTAL_TEST}\n    def test_code(self):\n        self.assertEqual(total([20, 30], "TEN"), 45)\n\n    def test_unknown_code(self):\n        with self.assertRaises(ValueError):\n            total([20, 30], "NOPE")\n`,
  },
  RECEIPT: {
    file: "receipt",
    code: 'def line(code, saved):\n    return f"{code:<12}-{saved:.2f}"\n',
    test: 'import unittest\n\nfrom receipt import line\n\n\nclass Receipt(unittest.TestCase):\n    def test_line(self):\n        self.assertEqual(line("TEN", 5), "TEN         -5.00")\n',
  },
};

const REPORT = `The checkout takes discount codes, on main.

  Try it:    python3 -c 'import checkout; print(checkout.total([50], "TEN"))'
  Changed:   total() in checkout.py takes a code, receipt.py writes its line
  Verified:  make test → 4 tests, OK
  PRs:       #12 · discount codes · merged
  Assumed:   a code lowers the whole order
  Deferred:  none
  Next:      nothing`;

const todo = (codes: string, receipt: string, ship: string): Call => ["todo", { items: [
  { text: "codes: percentage off, unknown ones refused", status: codes },
  { text: "the code on the receipt", status: receipt },
  { text: "one PR, merged", status: ship },
] }];

// The scripted model: it answers by what the request already holds, not by how many came before.
function answer(body: string): Reply {
  const has = (text: string) => body.includes(text);
  const turns = body.split('"role":"assistant"').length - 1;
  if (has("You are the judge of an autonomous engineering run")) return { say: has("#12 merged") ? '{"verdict":"met","gaps":[],"progress":true,"wait":false,"proved":[]}' : '{"verdict":"not_met","gaps":["merge #12 once its checks pass"],"progress":true,"wait":true,"proved":[]}', ms: 500 };
  if (has("agent on a team run by a coordinator")) {
    const work = WORK[has("CHECKOUT") ? "CHECKOUT" : "RECEIPT"] as (typeof WORK)[string];
    const check = { command: `python3 -m unittest -q test_${work.file}` };
    const put = (path: string, text: string, was?: string): Call => (was ? ["edit", { path, edits: [{ old: was, new: text }] }] : ["write", { path, content: text }]);
    const steps: Reply[] = [
      { calls: [["read", { path: "checkout.py" }], ["read", { path: "test_checkout.py" }]], ms: 700 },
      { calls: [put(`test_${work.file}.py`, work.test, work.was?.test)], ms: 1500 },
      { calls: [["bash", check, "red"]], ms: 500 },
      { calls: [put(`${work.file}.py`, work.code, work.was?.code)], ms: 1700 },
      { calls: [["bash", check]], ms: 500 },
      { say: `Status: done\n${work.file}.py is in, its tests pass.`, ms: 700 },
    ];
    return steps[Math.min(turns, steps.length - 1)] as Reply;
  }
  if (turns === 0) return { calls: [["done_when", { items: ["a code lowers the total", "make test exits 0", "the PR is merged"] }], ["read", { path: "checkout.py" }], todo("pending", "pending", "pending")], ms: 900 };
  if (turns === 1) return { calls: Object.entries(WORK).map(([name, w]): Call => ["task", { role: "worker", prompt: `${name}: write ${w.file}.py, its test first`, files_owned: [`${w.file}.py`, `test_${w.file}.py`], why: "its slice", background: true }]), ms: 700 };
  const [codes, receipt] = [has("checkout.py is in"), has("receipt.py is in")];
  if (!codes || !receipt) return codes || receipt ? { calls: [todo(codes ? "done" : "in_progress", receipt ? "done" : "in_progress", "pending")], ms: 400 } : { say: "Two workers build it: the codes, and the receipt.", ms: 500 };
  const ship: [string, Reply][] = [
    ['"command":"make test"', { calls: [["bash", { command: "make test" }]], ms: 500 }],
    ["git switch", { calls: [["bash", { command: "git switch -c discount-codes && git add -A" }]], ms: 400 }],
    ["git commit", { calls: [["bash", { command: "git commit -m 'feat: discount codes'" }]], ms: 400 }],
    ["git push", { calls: [["bash", { command: "git push -u origin discount-codes" }]], ms: 400 }],
    ['"action":"create"', { calls: [["pr_write", { action: "create", title: "feat: discount codes", body: "A code takes a percentage off the order and shows on the receipt." }]], ms: 500 }],
    ['"action":"wait"', { calls: [["pr", { action: "wait", pr: 12 }]], ms: 400 }],
    ['"action":"merge"', has("verdict: green") ? { calls: [["pr_write", { action: "merge", pr: 12 }]], ms: 500 } : { say: "Waiting for CI on #12.", ms: 300 }],
    ['"status":"done"},{"text":"one PR, merged","status":"done"', { calls: [todo("done", "done", "done")], ms: 300 }],
  ];
  const next = ship.find(([done]) => !body.replaceAll("\\\"", '"').slice(body.indexOf('"messages"')).includes(done));
  return next ? next[1] : { say: REPORT, ms: 600 };
}

const MODELS = [
  { id: "claude-opus-5-5", context_length: 1_000_000, supported_parameters: ["tools"], pricing: { prompt: "0.000005", completion: "0.000025", input_cache_read: "0.0000005" } },
  { id: "glm-5.4", context_length: 200_000, supported_parameters: ["tools"], pricing: { prompt: "0.0000006", completion: "0.0000022", input_cache_read: "0.0000001" } },
];

type Part = { type: string; tool_use_id?: string; content?: unknown; is_error?: boolean };

// The first tool result that is not what the script counts on. The script goes on by the calls a
// request holds, so none of them may have failed: the report would tell of work that is not there.
export function unexpected(messages: { content: string | Part[] }[]): string | undefined {
  const results = messages.flatMap(({ content }) => (typeof content === "string" ? [] : content)).filter((part) => part.type === "tool_result");
  const wrong = results.find((part) => (part.is_error === true) !== part.tool_use_id?.endsWith("_red"));
  return wrong && `a call ${wrong.is_error ? "failed" : "was to fail and did not"}: ${JSON.stringify(wrong.content)}`;
}

// An Anthropic-compatible provider on this machine. Tokens are counted from the bytes sent.
function provider(stop: (why: string) => void) {
  const before = new Map<string, number>(); // what an agent sent last time is its cache now
  return Bun.serve({
    hostname: "127.0.0.1", port: 0, idleTimeout: 60,
    async fetch(request) {
      if (request.method === "GET") return new URL(request.url).pathname.endsWith("/models") ? Response.json({ data: MODELS.map((m) => ({ type: "model", display_name: m.id, ...m })), has_more: false }) : new Response("{}", { status: 404 });
      const body = await request.text();
      const { model, messages } = JSON.parse(body) as { model: string; messages: { content: string | Part[] }[] };
      const wrong = unexpected(messages);
      if (wrong) {
        stop(wrong);
        return new Response("{}", { status: 400 });
      }
      const reply = answer(body);
      const agent = request.headers.get("x-session-id") ?? "";
      const [input, cached] = [Math.round(body.length / 4), before.get(agent) ?? 0];
      before.set(agent, input);
      const blocks = [...(reply.say ? [{ type: "text", text: reply.say }] : []), ...(reply.calls ?? []).map(([name, args, red], i) => ({ type: "tool_use", id: `t${input}_${i}${red ? "_red" : ""}`, name, input: args }))];
      const events = async function* () {
        const event = (type: string, data: object) => `event: ${type}\ndata: ${JSON.stringify({ type, ...data })}\n\n`;
        await Bun.sleep(reply.ms);
        yield event("message_start", { message: { id: `m${input}`, type: "message", role: "assistant", model, content: [], stop_reason: null, stop_sequence: null, usage: { input_tokens: Math.max(1, input - cached), cache_read_input_tokens: Math.min(input, cached), output_tokens: 1 } } });
        for (const [index, block] of blocks.entries()) {
          yield event("content_block_start", { index, content_block: "text" in block ? { type: "text", text: "" } : { ...block, input: {} } });
          const pieces = "text" in block ? (block.text.match(/[\s\S]{1,16}/g) ?? []).map((text) => ({ type: "text_delta", text })) : [{ type: "input_json_delta", partial_json: JSON.stringify(block.input) }];
          for (const delta of pieces) {
            yield event("content_block_delta", { index, delta });
            await Bun.sleep(25);
          }
          yield event("content_block_stop", { index });
        }
        yield event("message_delta", { delta: { stop_reason: reply.calls ? "tool_use" : "end_turn", stop_sequence: null }, usage: { output_tokens: Math.round(JSON.stringify(blocks).length / 3) } });
        yield event("message_stop", {});
      };
      const encoder = new TextEncoder();
      return new Response(new ReadableStream({ async start(out) { for await (const e of events()) out.enqueue(encoder.encode(e)); out.close(); } }), { headers: { "content-type": "text/event-stream" } });
    },
  });
}

// A `gh` that knows one pull request: its one check runs for three seconds, then it is green, and a
// merge squashes it onto main of the remote, a directory here. Main has no checks of its own.
const GH = (state: string, status: string, remote: string) => `#!/bin/sh
case "$*" in
  "auth token"*) echo gho_demo ;;
  "repo view"*) echo acme/shop ;;
  "pr create"*) git rev-parse HEAD > '${state}'; date +%s > '${state}.at'; echo https://github.com/acme/shop/pull/12 ;;
  "pr merge"*"--match-head-commit $(cat '${state}')"*)
    tip=$(git -C '${remote}' -c user.name=acme -c user.email=acme@example.com commit-tree "$(cat '${state}')^{tree}" -p main -m 'feat: discount codes (#12)') &&
      git -C '${remote}' update-ref refs/heads/main "$tip" && echo "$tip" > '${state}.merged' ;;
  "pr merge"*) echo "the head is not what was to be merged" >&2; exit 1 ;;
  "pr view"*)
    open=OPEN; commit=null
    [ ! -f '${state}.merged' ] || { open=MERGED; commit="{\\"oid\\":\\"$(cat '${state}.merged')\\"}"; }
    echo "{\\"state\\":\\"$open\\",\\"headRefOid\\":\\"$(cat '${state}')\\",\\"mergeCommit\\":$commit,\\"url\\":\\"https://github.com/acme/shop/pull/12\\"}" ;;
  *compare/*) echo 0 ;;
  *"object(oid:"*) # what the merge started on main
    main=$(cat '${state}.merged')
    echo "{\\"data\\":{\\"repository\\":{\\"ref\\":{\\"target\\":{\\"oid\\":\\"$main\\"}},\\"object\\":{\\"committedDate\\":\\"$(date -u +%Y-%m-%dT%H:%M:%SZ)\\",\\"checkSuites\\":{\\"nodes\\":[]},\\"statusCheckRollup\\":null}}}}" ;;
  *graphql*)
    check='"status": "COMPLETED", "conclusion": "SUCCESS"'
    [ $(( $(date +%s) - $(cat '${state}.at') )) -ge 3 ] || check='"status": "IN_PROGRESS", "conclusion": null'
    open=OPEN; [ ! -f '${state}.merged' ] || open=MERGED
    sed -e "s/@HEAD@/$(cat '${state}')/" -e "s/@CHECK@/$check/" -e "s/@STATE@/$open/" '${status}' ;;
  *) echo '[]' ;;
esac
`;

// None of the caller's environment but PATH: with their git config, hooks or GIT_DIR, the demo's
// commits would run their hooks or land in their repository.
const ENV = { PATH: process.env.PATH ?? "/usr/bin:/bin", LANG: "C.UTF-8", GIT_CONFIG_NOSYSTEM: "1" };

function run(cmd: string[], cwd: string): string {
  const done = Bun.spawnSync(cmd, { cwd, env: ENV, stderr: "pipe" });
  if (!done.success) throw new Error(`${cmd.join(" ")}: ${done.stderr.toString().trim()}`);
  return done.stdout.toString();
}

// The demo project with a remote that is a directory here, and the fake gh with its one status.
export function project(dir: string): { shop: string; bin: string; remote: string } {
  const [shop, bin, remote] = [join(dir, "shop"), join(dir, "bin"), join(dir, "shop.git")];
  for (const d of [shop, bin, join(dir, "home", ".lol")]) mkdirSync(d, { recursive: true, mode: 0o700 });
  for (const [name, text] of Object.entries(FILES)) writeFileSync(join(shop, name), text);
  run(["git", "init", "-qb", "main"], shop);
  for (const [key, value] of [["user.name", "me"], ["user.email", "me@example.com"], [`url.${remote}.insteadOf`, "https://github.com/acme/shop.git"]] as const) run(["git", "config", key, value], shop);
  run(["git", "add", "-A"], shop);
  run(["git", "commit", "-qm", "the shop"], shop);
  run(["git", "clone", "-q", "--bare", shop, remote], dir);
  run(["git", "remote", "add", "origin", "https://github.com/acme/shop.git"], shop);
  run(["git", "fetch", "-q", "origin"], shop);
  run(["git", "branch", "-q", "-u", "origin/main"], shop);
  const status = JSON.parse(readFileSync(join(ROOT, "tests/fixtures/gh/status_green.json"), "utf8"));
  const pr = status.data.repository.pullRequest;
  Object.assign(pr, { url: "https://github.com/acme/shop/pull/12", state: "@STATE@", headRefOid: "@HEAD@", reviewDecision: null, baseRef: { target: { statusCheckRollup: null } } });
  const contexts = pr.commits.nodes[0].commit.statusCheckRollup.contexts;
  contexts.nodes = contexts.nodes.filter((n: { name?: string }) => n.name === "test");
  // The fixture's dates are old: a check that has run for days would read as stalled.
  const text = JSON.stringify(status, null, 1).replace(/"status": "COMPLETED",\s*"conclusion": "SUCCESS"/, "@CHECK@").replace(/"2026-[^"]*Z"/g, JSON.stringify(new Date().toISOString().replace(/\.\d+/, "")));
  writeFileSync(join(dir, "status.json"), text);
  writeFileSync(join(bin, "gh"), GH(join(dir, "pr"), join(dir, "status.json"), remote));
  chmodSync(join(bin, "gh"), 0o755);
  return { shop, bin, remote };
}

async function record(lol: string, cols: number): Promise<Screen> {
  const dir = mkdtempSync(join(tmpdir(), "lol-record-"));
  let wrong = "";
  const server = provider((why) => (wrong ||= why));
  const tmux = (...args: string[]) => run(["tmux", "-S", join(dir, "tmux"), "-f", "/dev/null", ...args], dir);
  try {
    const { shop, bin, remote } = project(dir);
    writeFileSync(join(dir, "home/.lol/config.toml"), `[work]\nurl = "http://127.0.0.1:${server.port}"\nkey = "demo"\n`, { mode: 0o600 });
    // No https goes out: auto staff then goes by the scripted provider's prices.
    const env = [`HOME=${join(dir, "home")}`, `PATH=${bin}:/usr/bin:/bin`, "TERM=tmux-256color", "LANG=C.UTF-8", "GIT_CONFIG_NOSYSTEM=1", "LOL_NO_UPDATE_CHECK=1", "HTTPS_PROXY=http://127.0.0.1:9"];
    tmux("set", "-g", "remain-on-exit", "on", ";", "new-session", "-d", "-x", String(cols), "-y", "60", "-c", shop, "env", "-i", ...env, lol, "-m", "claude-opus-5-5");
    const samples: Sample[] = [];
    const start = performance.now();
    const look = () => {
      const rows = tmux("capture-pane", "-p", "-e", "-S", "-").split("\n");
      samples.push({ at: Math.round(performance.now() - start), rows });
      return rows.map(bare).join("\n");
    };
    const until = async (what: RegExp, seconds: number) => {
      for (const end = performance.now() + seconds * 1000; !what.test(look()); await Bun.sleep(60)) {
        if (wrong) throw new Error(`the run is not the one of the script: ${wrong}`);
        if (performance.now() > end) throw new Error(`after ${seconds} s the terminal does not show ${what}:\n${look()}`);
      }
    };
    await until(/─\n[^\n]*❯/, 10);
    // The list under `/` shows once: a frame of it per letter is a third of the page.
    for (const key of ASK.match(/^\/|(?<=^\/)\w+ |./gu) ?? []) {
      tmux("send-keys", "-l", key);
      await Bun.sleep(45);
      look();
    }
    tmux("send-keys", "Enter");
    await until(/^done · /m, 120); // half a minute of it for the look at what the merge started
    await Bun.sleep(1500); // the rows of the finished run go
    look();
    // What the report says of main, asked of main.
    run(["git", "clone", "-q", remote, "main"], dir);
    const tested = run(["sh", "-c", "make test 2>&1"], join(dir, "main"));
    if (!/^Ran 4 tests/m.test(tested)) throw new Error(`main is not what the report says: ${tested}`);
    return cut(samples, ASK, cols);
  } finally {
    Bun.spawnSync(["tmux", "-S", join(dir, "tmux"), "kill-server"], { stderr: "ignore" });
    await server.stop(true);
    rmSync(dir, { recursive: true, force: true });
  }
}

if (import.meta.main) {
  const [flag, path] = process.argv.slice(2);
  if (flag !== undefined && (flag !== "--lol" || !path)) {
    console.log("bun site/record.ts [--lol <path>]   records the landing page's run (2 min): site/run.json and its pictures");
    process.exit(flag === "-h" || flag === "--help" ? 0 : 2);
  }
  const given = path ?? Bun.which("lol");
  if (!given) throw new Error("no lol on PATH: pass --lol <path>");
  const lol = resolve(given); // tmux starts it in the demo's directory
  const version = run([lol, "-v"], ROOT).trim().replace(/^lol /, "");
  const recording: Recording = { version, date: new Date().toISOString().slice(0, 10), wide: await record(lol, 92), narrow: await record(lol, 42) };
  const out = join(import.meta.dir, "run.json");
  writeFileSync(out, `${JSON.stringify(recording)}\n`);
  console.log(`site: lol ${version}, ${recording.wide.frames.length} + ${recording.narrow.frames.length} frames → ${out}`);
  writeDemos(recording);
}

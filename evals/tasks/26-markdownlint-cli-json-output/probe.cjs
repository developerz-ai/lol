// Behaviour probes for "add a --json output mode" on markdownlint-cli.
// Usage: node probe.cjs <issues|multiple|clean|output-file|help>, run in the repo; exit 0 = holds.
// The CLI is the package's own bin. Any JSON shape is accepted (an array of issues, an object
// keyed by file, ...) on stdout or stderr: an issue is found when some object in the JSON holds
// the rule id (e.g. "MD009", alone or in a list) and the line number, and the file name
// appears in the output.
'use strict';
const {spawnSync} = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

function fail(msg, extra) {
  console.log(`FAIL: ${msg}`);
  if (extra) console.log(String(extra).slice(-2000));
  process.exit(1);
}

const pkg = JSON.parse(fs.readFileSync('package.json', 'utf8'));
const bin = path.resolve(typeof pkg.bin === 'string' ? pkg.bin : Object.values(pkg.bin)[0]);

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'mdl-probe-'));
process.on('exit', () => fs.rmSync(dir, {recursive: true, force: true}));
const files = {
  'alpha.md': '# Title\n\n### Skipped level\n\nTrailing spaces here   \n',
  'beta.md': '# Beta\n\nSome text\n\n\n\nMore text\n',
  'clean.md': '# Clean\n\nAll good.\n',
};
for (const [name, text] of Object.entries(files)) fs.writeFileSync(path.join(dir, name), text);

function cli(...args) {
  const r = spawnSync(process.execPath, [bin, ...args], {cwd: dir, encoding: 'utf8', timeout: 60000});
  if (r.error) fail(`cannot run the CLI: ${r.error.message}`);
  return r;
}

function parse(text) {
  try {
    return JSON.parse(text);
  } catch {
    return undefined;
  }
}

// The JSON the run produced: stdout first, then stderr.
function json(r) {
  for (const stream of [r.stdout, r.stderr]) {
    if (stream.trim()) {
      const v = parse(stream);
      if (v !== undefined) return {value: v, text: stream};
    }
  }
  fail(`--json gave no JSON (exit ${r.status})`, `stdout: ${r.stdout}\nstderr: ${r.stderr}`);
}

function objects(v, out = []) {
  if (Array.isArray(v)) v.forEach(x => objects(x, out));
  else if (v && typeof v === 'object') {
    out.push(v);
    Object.values(v).forEach(x => objects(x, out));
  }
  return out;
}

function hasRule(obj, rule) {
  return Object.values(obj).some(x =>
    (typeof x === 'string' && x.split(/[/, ]/).includes(rule)) ||
    (Array.isArray(x) && x.includes(rule)));
}

function expectIssue(out, rule, line) {
  const hit = objects(out.value).some(o => hasRule(o, rule) &&
    (line === undefined || lineOf(o) === line));
  if (!hit) fail(`no issue for ${rule}${line === undefined ? '' : ` at line ${line}`} in the JSON`, out.text);
}

// Each issue in the JSON with the fixture it belongs to: an object holding a rule id is an
// issue; its file is a fixture named by one of its own string values (e.g. fileName) or by the
// nearest enclosing object (a {file, issues} wrapper) or key (an object keyed by file).
function fixtureIn(s) {
  return typeof s === 'string' && Object.hasOwn(files, path.basename(s)) ? path.basename(s) : undefined;
}

function issuesByFile(v, file, out = []) {
  if (Array.isArray(v)) v.forEach(x => issuesByFile(x, file, out));
  else if (v && typeof v === 'object') {
    const own = Object.values(v).map(fixtureIn).find(Boolean) ?? file;
    const rules = Object.values(v).flatMap(x => (Array.isArray(x) ? x : [x]))
      .filter(x => typeof x === 'string').flatMap(x => x.split(/[/, ]/)).filter(x => /^MD\d{3}$/.test(x));
    if (rules.length) out.push({file: own, rules, obj: v});
    for (const [k, x] of Object.entries(v)) issuesByFile(x, fixtureIn(k) ?? own, out);
  }
  return out;
}

function expectFile(out, name) {
  if (!out.text.includes(name)) fail(`file ${name} is not named in the JSON`, out.text);
}

// The issue's line, from a field that names a line (not any number in the object: a column
// or a count must never stand in for it).
function lineOf(obj) {
  for (const [k, v] of Object.entries(obj)) {
    if (/^(line|lineno|linenumber|startline|line_number)$/i.test(k) && Number.isInteger(v)) return v;
  }
  return undefined;
}

const cases = {
  issues() {
    const out = json(cli('--json', 'alpha.md'));
    expectFile(out, 'alpha.md');
    expectIssue(out, 'MD001', 3);
    expectIssue(out, 'MD009', 5);
  },
  multiple() {
    const out = json(cli('--json', 'alpha.md', 'beta.md', 'clean.md'));
    const issues = issuesByFile(out.value);
    const orphan = issues.find(i => !i.file);
    if (orphan) fail(`an issue names no file: ${JSON.stringify(orphan.obj)}`, out.text);
    // Per file: the issues it has, and the other files' issues it must not have (a swap fails).
    const want = {
      'alpha.md': {has: [['MD001', 3], ['MD009', 5]], not: ['MD012']},
      'beta.md': {has: [['MD012']], not: ['MD001', 'MD009']},
      'clean.md': {has: [], not: null},
    };
    for (const [name, {has, not}] of Object.entries(want)) {
      const mine = issues.filter(i => i.file === name);
      for (const [rule, line] of has) {
        const hit = mine.some(i => i.rules.includes(rule) &&
          (line === undefined || lineOf(i.obj) === line));
        if (!hit) fail(`no ${rule}${line === undefined ? '' : ` at line ${line}`} issue for ${name}`, out.text);
      }
      const stray = mine.flatMap(i => i.rules).find(r => not === null || not.includes(r));
      if (stray) fail(`${stray} is attributed to ${name}, which does not have it`, out.text);
    }
  },
  clean() {
    const r = cli('--json', 'clean.md');
    if (r.status !== 0) fail(`a clean file must exit 0, got ${r.status}`, r.stdout + r.stderr);
    const text = (r.stdout + r.stderr).trim();
    if (text && parse(r.stdout.trim() || r.stderr.trim()) === undefined) {
      fail('a clean run printed something that is not JSON', text);
    }
    if (/MD0\d\d/.test(text)) fail('a clean file reported issues', text);
  },
  'output-file'() {
    const r = cli('--json', '--output', 'report.json', 'alpha.md');
    const file = path.join(dir, 'report.json');
    if (!fs.existsSync(file)) fail('--json --output wrote no file', r.stdout + r.stderr);
    const text = fs.readFileSync(file, 'utf8');
    const value = parse(text);
    if (value === undefined) fail('--json --output did not write JSON', text);
    const out = {value, text};
    expectFile(out, 'alpha.md');
    expectIssue(out, 'MD001', 3);
  },
  help() {
    const r = cli('--help');
    if (!/--json\b/.test(r.stdout + r.stderr)) fail('--help does not list --json', r.stdout + r.stderr);
  },
};

const name = process.argv[2];
if (!cases[name]) fail(`unknown case ${name}`);
cases[name]();
console.log('ok');

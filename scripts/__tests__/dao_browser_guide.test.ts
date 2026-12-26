import { execFileSync } from 'node:child_process';
import { readFileSync } from 'node:fs';
import path from 'node:path';
import { describe, expect, it } from 'vitest';

// `dao-browser skill --lite` prints a hand-written guide; the script runtime lives in
// dao_agent_script_run.cc. Keep the two describing the same API.
const root = path.resolve(__dirname, '..', '..');

function read(relative: string): string {
  return readFileSync(path.join(root, relative), 'utf8');
}

const runtime = read('src/dao/browser/agent_space/dao_agent_script_run.cc');
const guide = read('src/dao/browser/cli/dao_lite_guide.md');
const catalog = JSON.parse(read(
    'src/dao/browser/ui/webui/resources/agent/browser_tool_catalog.json')) as {
  tools: Array<{ name: string; clients: string[] }>;
};

function between(text: string, start: string, end: string): string {
  const from = text.indexOf(start);
  expect(from).toBeGreaterThanOrEqual(0);
  const to = text.indexOf(end, from + start.length);
  expect(to).toBeGreaterThan(from);
  return text.slice(from + start.length, to);
}

function runtimeMethods(body: string): string[] {
  return [...body.matchAll(/^ {4}(?:async )?([a-zA-Z]+)\(/gm)]
      .map(match => match[1]!)
      .filter(name => name !== 'constructor');
}

describe('existing tab access', () => {
  it('targets a known tab before asking for a guided selection', () => {
    const browser = read('src/dao/browser/cli/dao_browser_guide.md')
        .replace(/\s+/g, ' ');
    expect(browser).toContain('verbatim as `tab_id`');
    expect(browser).toContain('single UUID');
    expect(browser).toContain('`tab_title`');
    expect(browser).toContain('before calling');
    expect(browser).toContain('title and URL');
    expect(browser).toContain('TAB_NOT_FOUND');
    expect(browser).not.toContain('with the same `reason` and no `tab_id`');
  });
});

describe('dao-lite guide', () => {
  const spaceMethods =
      runtimeMethods(between(runtime, 'class Space {', '\n  }\n'));
  const daoMethods = [
    ...runtimeMethods(
        between(runtime, 'const dao = Object.freeze({', '\n  });')),
    'call',
  ];

  it('documents every Space method of the script runtime', () => {
    expect(spaceMethods.length).toBeGreaterThan(10);
    for (const method of spaceMethods) {
      expect(guide, `s.${method}`).toContain(`s.${method}(`);
    }
  });

  it.runIf(process.platform === 'win32')('preserves Unicode in the PowerShell stdin example', () => {
    const example = between(guide.replaceAll('\r\n', '\n'), '```powershell\n', '\n```');
    const pipe = /\| dao-browser run\b[^\n]*/;
    expect(example).toMatch(pipe);
    // Capture the exact bytes a native CLI would receive, without opening Dao.
    const sample = '// 中文 AI café 🌐?';
    const body = between(example, "@'\n", "\n'@");
    const script = example
        .replace("@'\n", `@'\n${sample}\n`)
        .replace(pipe, '| node -p "require(\'fs\').readFileSync(0).toString(\'base64\')"');
    const output = execFileSync('powershell.exe', [
      '-NoProfile', '-NonInteractive', '-OutputFormat', 'Text', '-EncodedCommand',
      Buffer.from(script, 'utf16le').toString('base64'),
    ], { timeout: 10000 });
    const received = Buffer.from(output.toString().trim(), 'base64').toString('utf8');
    expect(received.replaceAll('\r\n', '\n')).toBe(`${sample}\n${body}\n`);
  });

  it('provides the PowerShell encoding setting even with an older installed guide', () => {
    const example = between(guide.replaceAll('\r\n', '\n'), '```powershell\n', '\n```');
    const setting = example.split('\n').find(line => line.startsWith('$OutputEncoding ='));
    expect(setting).toBeDefined();
    for (const file of [
      'src/dao/browser/cli/dao_lite_entry_skill.md',
      'agent-plugins/claude-code/commands/dao-lite.md',
    ]) {
      expect(read(file), file).toContain(setting!);
    }
  });

  it('documents every dao.* function of the script runtime', () => {
    for (const method of daoMethods) {
      expect(guide, `dao.${method}`).toContain(`dao.${method}(`);
    }
  });

  it('only documents methods the runtime has', () => {
    for (const [, method] of guide.matchAll(/`s\.([a-zA-Z]+)\(/g)) {
      expect(spaceMethods, `s.${method}`).toContain(method);
    }
    for (const [, method] of guide.matchAll(/`(?:await )?dao\.([a-zA-Z]+)\(/g)) {
      expect(daoMethods, `dao.${method}`).toContain(method);
    }
  });

  it('names only tools that local agents can call', () => {
    const mcpTools = new Set(catalog.tools
        .filter(tool => tool.clients.includes('mcp'))
        .map(tool => tool.name));
    const table = between(guide, '| Method | Tool |', '\n\n');
    const rows = table.split('\n').filter(row => row.startsWith('| `'));
    expect(rows.length).toBeGreaterThan(10);
    for (const row of rows) {
      // The tool cell starts with the tools it wraps, then explains them.
      const lead = /^\s*((?:`[a-z_]+`(?:\s*\/\s*)?)+)/.exec(
          row.split('|')[2]!);
      for (const [, tool] of (lead?.[1] ?? '').matchAll(/`([a-z_]+)`/g)) {
        expect(mcpTools, tool).toContain(tool);
      }
    }
  });
});

import {spawn} from 'node:child_process';
import {PassThrough} from 'node:stream';
import {stripVTControlCharacters} from 'node:util';
import {describe, expect, it, vi} from 'vitest';
import * as utils from '../../utils.js';

import {
  formatCleanupConfirmation,
  formatCleanupSelectionStatus,
  formatCleanupSpaceEstimate,
  getCleanupCandidates,
  getCleanupGroups,
  getCleanupSpaceEstimate,
  parseR2ListOutput,
  uploadCommand,
} from '../upload.js';

vi.mock('node:child_process', async importOriginal => ({
  ...await importOriginal<typeof import('node:child_process')>(),
  spawn: vi.fn(() => {throw new Error('Unexpected Wrangler invocation');}),
}));

describe('upload cleanup helpers', () => {
  it('sums known cleanup sizes and reports unknown object sizes', () => {
    expect(getCleanupSpaceEstimate([])).toEqual({
      knownBytes: 0,
      unknownSizeCount: 0,
    });
    expect(getCleanupSpaceEstimate([
      {key: 'one.dmg', size: 1024},
      {key: 'two.delta', size: 512},
      {key: 'unknown.dmg'},
    ])).toEqual({
      knownBytes: 1536,
      unknownSizeCount: 1,
    });
  });

  it('formats complete and partial cleanup space estimates', () => {
    expect(formatCleanupSpaceEstimate([]))
        .toBe('Estimated space to free: 0 B');
    expect(formatCleanupSpaceEstimate([
      {key: 'one.dmg', size: 1024 * 1024},
      {key: 'two.delta', size: 512 * 1024},
    ])).toBe('Estimated space to free: 1.5 MB');
    expect(formatCleanupSpaceEstimate([
      {key: 'one.dmg', size: 1024 * 1024},
      {key: 'unknown.delta'},
    ])).toBe(
        'Estimated space to free: at least 1.0 MB (1 object size unknown)');
    expect(formatCleanupSpaceEstimate([
      {key: 'unknown-one.dmg'},
      {key: 'unknown-two.delta'},
    ])).toBe(
        'Estimated space to free: at least 0 B (2 object sizes unknown)');
  });

  it('formats cleanup selection count with its space estimate', () => {
    const selected = [
      {
        key: 'dao-browser-1.0.1-mac-arm64.dmg',
        version: '1.0.1',
        size: 1024,
      },
      {key: 'Dao2.0-1.0.delta', version: '2.0', size: 512},
    ];

    expect(formatCleanupSelectionStatus(selected, 5)).toBe(
        'Selected 2/5 objects · Estimated space to free: 1.5 KB');
  });

  it('formats cleanup confirmation with the selected space estimate', () => {
    expect(formatCleanupConfirmation([
      {
        key: 'dao-browser-1.0.1-mac-arm64.dmg',
        version: '1.0.1',
        size: 1024,
      },
      {key: 'Dao2.0-1.0.delta', version: '2.0', size: 512},
    ])).toBe(
        'Delete 2 object(s) permanently? ' +
        'Estimated space to free: 1.5 KB [Y/n] ');
  });

  it('parses wrangler R2 list JSON object arrays and result wrappers', () => {
    expect(parseR2ListOutput(JSON.stringify([
      {
        key: 'dao-browser-0.4.0-mac-arm64.dmg',
        size: 123,
        uploaded: '2026-01-01T00:00:00.000Z',
      },
    ]))).toEqual([
      {
        key: 'dao-browser-0.4.0-mac-arm64.dmg',
        size: 123,
        uploaded: '2026-01-01T00:00:00.000Z',
      },
    ]);

    expect(parseR2ListOutput(JSON.stringify({
      objects: [
        {
          key: 'releases/dao-browser-0.5.0-mac-arm64.dmg',
          size: 456,
        },
      ],
    }))).toEqual([
      {
        key: 'releases/dao-browser-0.5.0-mac-arm64.dmg',
        size: 456,
      },
    ]);
  });

  it('selects old Dao release objects oldest first while keeping the latest versions', () => {
    const candidates = getCleanupCandidates([
      {key: 'dao-browser-0.3.0-mac-arm64.dmg', size: 10},
      {key: 'dao-browser-0.4.0-mac-arm64.dmg', size: 20},
      // Sparkle delta naming: Dao<to>-<from>.delta (CFBundleVersion)
      {key: 'Dao4.0-3.0.delta', size: 5},
      {key: 'dao-browser-0.5.0-mac-arm64.dmg', size: 30},
      {key: 'Dao5.0-4.0.delta', size: 6},
      {key: 'appcast.xml', size: 40},
      {key: 'notes.txt', size: 50},
    ], 1);

    // DMGs: keep 0.5.0 → delete 0.4.0 and 0.3.0
    // Deltas: keep Dao5.0 (latest) → delete Dao4.0
    expect(candidates.map((c) => c.key)).toEqual([
      'dao-browser-0.3.0-mac-arm64.dmg',
      'dao-browser-0.4.0-mac-arm64.dmg',
      'Dao4.0-3.0.delta',
    ]);
    expect(candidates.map((c) => c.version)).toEqual([
      '0.3.0',
      '0.4.0',
      '4.0',
    ]);
  });

  it('keeps DMGs and deltas independently — delta build numbers do not pollute DMG keep set', () => {
    // DMG versions: 1.0.44, 1.0.45, 1.0.46 (keep 2 → protect 1.0.46 + 1.0.45)
    // Delta build numbers: 13.0, 14.0, 15.0 (keep 2 → protect 15.0 + 14.0)
    const candidates = getCleanupCandidates([
      {key: 'dao-browser-1.0.44-mac-arm64.dmg', size: 100},
      {key: 'dao-browser-1.0.45-mac-arm64.dmg', size: 100},
      {key: 'dao-browser-1.0.46-mac-arm64.dmg', size: 100},
      {key: 'Dao13.0-12.0.delta', size: 10},
      {key: 'Dao14.0-13.0.delta', size: 10},
      {key: 'Dao15.0-14.0.delta', size: 10},
    ], 2);

    expect(candidates.map((c) => c.key)).toEqual([
      'dao-browser-1.0.44-mac-arm64.dmg',
      'Dao13.0-12.0.delta',
    ]);
  });

  it('protects the latest Windows versions and their metadata independently of Mac releases', () => {
    const candidates = getCleanupCandidates([
      {key: 'dao-browser-1.0.44-mac-arm64.dmg'},
      {key: 'dao-browser-1.0.45-mac-arm64.dmg'},
      {key: 'dao-browser-1.0.46-mac-arm64.dmg'},
      {key: 'Dao13.0-12.0.delta'},
      {key: 'Dao14.0-13.0.delta'},
      {key: 'Dao15.0-14.0.delta'},
      ...['1.0.9', '1.0.10', '1.0.11'].flatMap((version) => [
        {key: `dao-browser-${version}-windows-x64.exe`},
        {key: `dao-browser-${version}-windows-x64.exe.sha256`},
        {key: `dao-browser-${version}-windows-x64.update.json`},
      ]),
    ], 2);

    expect(candidates.map((item) => item.key)).toEqual([
      'dao-browser-1.0.44-mac-arm64.dmg',
      'Dao13.0-12.0.delta',
      'dao-browser-1.0.9-windows-x64.exe',
      'dao-browser-1.0.9-windows-x64.exe.sha256',
      'dao-browser-1.0.9-windows-x64.update.json',
    ]);
  });

  it('recognizes only supported Windows release artifacts, including prefixed keys', () => {
    const candidates = getCleanupCandidates([
      {key: 'releases/dao-browser-1.0.1-windows-x64.exe'},
      {key: 'releases/dao-browser-1.0.1-windows-x64.exe.sha256'},
      {key: 'releases/dao-browser-1.0.1-windows-x64.update.json'},
      {key: 'windows-update.json'},
      {key: 'appcast.xml'},
      {key: 'other-1.0.1-windows-x64.exe'},
      {key: 'dao-browser-1.0.1-windows-arm64.exe'},
      {key: 'dao-browser-1.0.1-windows-x64-debug.exe'},
      {key: 'dao-browser-1.0.1-windows-x64-debug.exe.sha256'},
      {key: 'dao-browser-1.0.1-windows-x64.exe.backup'},
      {key: 'dao-browser-1.0.1-windows-x64.update.json.backup'},
    ], 0);

    expect(candidates.map((item) => item.key)).toEqual([
      'releases/dao-browser-1.0.1-windows-x64.exe',
      'releases/dao-browser-1.0.1-windows-x64.exe.sha256',
      'releases/dao-browser-1.0.1-windows-x64.update.json',
    ]);
    expect(candidates.map((item) => item.version)).toEqual([
      '1.0.1', '1.0.1', '1.0.1',
    ]);
  });

  it('groups both platforms by version and keeps orphaned metadata separate', () => {
    const candidates = getCleanupCandidates([
      {key: 'dao-browser-1.0.1-mac-arm64.dmg'},
      {key: 'Dao2.0-1.0.delta'},
      {key: 'releases/dao-browser-1.0.1-windows-x64.exe'},
      {key: 'releases/dao-browser-1.0.1-windows-x64.exe.sha256'},
      {key: 'releases/dao-browser-1.0.1-windows-x64.update.json'},
      {key: 'other/dao-browser-1.0.1-windows-x64.exe.sha256'},
      {key: 'releases/dao-browser-1.0.0-windows-x64.update.json'},
    ], 0);
    const groups = getCleanupGroups(candidates);
    expect(groups.map((group) => group.objects.map((item) => item.key))).toEqual([
      [
        'dao-browser-1.0.1-mac-arm64.dmg',
        'Dao2.0-1.0.delta',
        'releases/dao-browser-1.0.1-windows-x64.exe',
        'releases/dao-browser-1.0.1-windows-x64.exe.sha256',
        'releases/dao-browser-1.0.1-windows-x64.update.json',
      ],
      ['releases/dao-browser-1.0.0-windows-x64.update.json'],
      ['other/dao-browser-1.0.1-windows-x64.exe.sha256'],
    ]);
  });

  it('orders releases numerically and excludes protected files from mixed versions', () => {
    const candidates = getCleanupCandidates([
      {key: 'dao-browser-1.0.10-mac-arm64.dmg'},
      {key: 'dao-browser-1.0.11-mac-arm64.dmg'},
      {key: 'dao-browser-1.0.12-mac-arm64.dmg'},
      {key: 'dao-browser-1.0.9-windows-x64.exe'},
      {key: 'dao-browser-1.0.10-windows-x64.exe'},
      {key: 'dao-browser-1.0.11-windows-x64.exe'},
      {key: 'dao-browser-1.0.11-windows-x64.update.json'},
    ], 1);

    const groups = getCleanupGroups(candidates);
    expect(groups.map((group) => group.version)).toEqual(['1.0.9', '1.0.10', '1.0.11']);
    expect(groups.map((group) => group.objects.map((item) => item.key))).toEqual([
      ['dao-browser-1.0.9-windows-x64.exe'],
      ['dao-browser-1.0.10-mac-arm64.dmg', 'dao-browser-1.0.10-windows-x64.exe'],
      ['dao-browser-1.0.11-mac-arm64.dmg'],
    ]);
  });

  it('counts a selected Windows installer and its metadata in the space estimate', () => {
    const candidates = getCleanupCandidates([
      {key: 'dao-browser-1.0.1-windows-x64.exe', size: 1024},
      {key: 'dao-browser-1.0.1-windows-x64.exe.sha256', size: 512},
      {key: 'dao-browser-1.0.1-windows-x64.update.json'},
    ], 0);
    const selected = getCleanupGroups(candidates)[0].objects;

    expect(getCleanupSpaceEstimate(selected)).toEqual({
      knownBytes: 1536,
      unknownSizeCount: 1,
    });
    expect(formatCleanupSelectionStatus(selected, candidates.length)).toBe(
        'Selected 3/3 objects · Estimated space to free: at least 1.5 KB (1 object size unknown)');
    expect(formatCleanupConfirmation(selected)).toBe(
        'Delete 3 object(s) permanently? ' +
        'Estimated space to free: at least 1.5 KB (1 object size unknown) [Y/n] ');
  });

  it.each(['before', 'after'])('previews one version with --dry-run %s cleanup', async (position) => {
    const input = Object.assign(new PassThrough(), {
      isTTY: true, isRaw: false,
      setRawMode(mode: boolean) {this.isRaw = mode; return this;},
    });
    vi.spyOn(process, 'stdin', 'get').mockReturnValue(input as unknown as typeof process.stdin);
    vi.spyOn(process, 'stdout', 'get').mockReturnValue(
        Object.assign(new PassThrough(), {isTTY: true}) as unknown as typeof process.stdout);
    const output = vi.spyOn(console, 'log').mockImplementation(() => {});
    vi.spyOn(utils, 'which').mockReturnValue('wrangler');
    vi.stubEnv('R2_BUCKET', 'default-bucket');
    vi.stubEnv('CLOUDFLARE_ACCOUNT_ID', 'test-account');
    vi.stubEnv('CLOUDFLARE_API_TOKEN', 'test-token');
    const firstRelease = [
      {key: 'dao-browser-1.0.1-mac-arm64.dmg', size: 1024},
      {key: 'Dao2.0-1.0.delta', size: 1024},
      {key: 'dao-browser-1.0.1-windows-x64.exe', size: 1024},
      {key: 'dao-browser-1.0.1-windows-x64.exe.sha256', size: 512},
      {key: 'dao-browser-1.0.1-windows-x64.update.json', size: 512},
    ];
    const list = vi.fn(async (_url: URL) => new Response(JSON.stringify({
      success: true,
      result: [
        ...firstRelease,
        {key: 'dao-browser-1.0.2-mac-arm64.dmg', size: 1024},
        {key: 'Dao3.0-2.0.delta'},
      ].map((item) => ({...item, key: 'releases/' + item.key})),
    })));
    vi.stubGlobal('fetch', list);
    const lines = () => output.mock.calls.map((args) => stripVTControlCharacters(args.join('')));
    const flags = ['--dry-run', '--bucket', 'test-bucket', '--prefix', 'releases/'];
    const args = position === 'before' ? [...flags, 'cleanup'] : ['cleanup', ...flags];
    const running = uploadCommand.parseAsync([...args, '--keep', '0'], {from: 'user'});

    try {
      await vi.waitFor(() => expect(input.listenerCount('keypress')).toBe(1));
      const [url] = list.mock.calls[0];
      expect(url.pathname).toContain('/buckets/test-bucket/objects');
      expect(url.searchParams.get('prefix')).toBe('releases/');
      expect(lines().filter((line) => line.includes('1.0.1'))).toEqual([
        expect.stringMatching(/1\.0\.1\s+4\.0 KB\s+macOS \+ Windows · 5 objects/),
      ]);
      expect(lines().at(-2)).toMatch(/1\.0\.2\s+≥1\.0 KB\s+macOS/);
      expect(lines().at(-1)).toContain('Showing 1-2/2.');
      input.write('a');
      expect(lines().at(-1)).toContain(
          'Selected 7/7 objects · Estimated space to free: at least 5.0 KB');
      input.write('i');
      expect(lines().at(-1)).toContain(
          'Selected 0/7 objects · Estimated space to free: 0 B');
      input.write('j ');
      expect(lines().at(-1)).toContain('Selected 2/7 objects');
      input.write('i');
      expect(lines().at(-1)).toContain(
          'Selected 5/7 objects · Estimated space to free: 4.0 KB');
      input.write('\r');
      await vi.waitFor(() => expect(lines().at(-1)).toContain('delete releases/dao-browser-1.0.1'));
      input.write('y\r');
      await running;
      expect(spawn).not.toHaveBeenCalled();
      expect(lines().filter((line) => line.startsWith('[dry-run] delete'))).toEqual(
          firstRelease.map(({key}) => `[dry-run] delete r2://test-bucket/releases/${key}`));
    } finally {
      input.end('q\r');
      await running.catch(() => {});
      vi.unstubAllEnvs();
      vi.unstubAllGlobals();
      vi.restoreAllMocks();
    }
    expect(input.isRaw).toBe(false);
    expect(input.listenerCount('keypress')).toBe(0);
  });

  it('associates deleted DMGs with deltas by release order', () => {
    const candidates = getCleanupCandidates([
      {key: 'dao-browser-1.0.44-mac-arm64.dmg', size: 100},
      {key: 'dao-browser-1.0.45-mac-arm64.dmg', size: 100},
      {key: 'dao-browser-1.0.46-mac-arm64.dmg', size: 100},
      {key: 'Dao13.0-12.0.delta', size: 10},
      {key: 'Dao14.0-13.0.delta', size: 10},
      {key: 'Dao15.0-14.0.delta', size: 10},
    ], 1);

    expect(candidates.map((c) => c.key)).toEqual([
      'dao-browser-1.0.44-mac-arm64.dmg',
      'dao-browser-1.0.45-mac-arm64.dmg',
      'Dao13.0-12.0.delta',
      'Dao14.0-13.0.delta',
    ]);

    const groups = getCleanupGroups(candidates);
    expect(groups.map((group) => group.objects.map((item) => item.key))).toEqual([
      ['dao-browser-1.0.44-mac-arm64.dmg', 'Dao13.0-12.0.delta'],
      ['dao-browser-1.0.45-mac-arm64.dmg', 'Dao14.0-13.0.delta'],
    ]);
  });

  it('counts shared deltas once and keeps unmatched builds individually selectable', () => {
    const candidates = getCleanupCandidates([
      {key: 'dao-browser-1.0.44-mac-arm64.dmg'},
      {key: 'dao-browser-1.0.44-mac-x64.dmg'},
      {key: 'dao-browser-1.0.45-windows-x64.exe'},
      {key: 'Dao12.0-11.0.delta'},
      {key: 'Dao13.0-12.0.delta'},
      {key: 'Dao13.0-11.0.delta'},
    ], 0);

    const groups = getCleanupGroups(candidates);
    expect(groups.map((group) => group.objects.map((item) => item.key))).toEqual([
      [
        'dao-browser-1.0.44-mac-arm64.dmg',
        'dao-browser-1.0.44-mac-x64.dmg',
        'Dao13.0-11.0.delta',
        'Dao13.0-12.0.delta',
      ],
      ['dao-browser-1.0.45-windows-x64.exe'],
      ['Dao12.0-11.0.delta'],
    ]);
  });

  it('does not expose a non-interactive cleanup delete option', () => {
    const cleanupCommand = uploadCommand.commands.find(
        (command) => command.name() === 'cleanup');

    expect(cleanupCommand).toBeDefined();
    expect(cleanupCommand!.helpInformation()).not.toContain('--yes');
  });
});

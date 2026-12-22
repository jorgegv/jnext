import type { On } from 'claude-code'
import { expect, mock, test } from 'claude-code/testing'
import { LOCAL_LANES, parseSlot, probeLanes } from '../hooks/register'

const PANE = {
  plugin: 'run-status',
  component: 'Pane',
  requestId: 'run-status',
  props: {
    title: 'Run status',
    isFocused: false,
    bodyColumns: 80,
    placement: 'dock',
    scroll: { offset: 0, bodyRows: 40 },
    view: {},
  },
} as const

const SLOT = '#!/bin/sh\nexport JNEXT_REMOTE_RUN_HOSTS="host-a host-b" JNEXT_REMOTE_RUN_DIR=~/work-dir/\n'

const AGENTS = [
  '| slot | agent | role | issue | worktree | state |',
  '|---|---|---|---|---|---|',
  '| nonepic-3 | impl-580 | implementer | #580 | ~/tmp/worktrees/jnext/gh580 | dispatched 09:20 |',
  '| - | - | - | #579 | ~/tmp/worktrees/jnext/gh579 | plan GO; HELD until #577 lands |',
].join('\n')

test('a refresh lays out running, waiting, queue and remotes', async ($, on) => {
  on('clock.now', () => ({ value: 1795700000000 }))
  on('session.cwd', () => ({ value: '/work/proj' }))
  on('env.get', () => ({ value: '/home/u' }))
  const probedHosts: string[] = []
  on('fs.list', () => ({ value: [{ name: '2026-11-26', kind: 'dir' as const, size: 0, mtimeMs: 0, isLink: false }] }))
  on('fs.read', (_, e) => {
    const path = String((e as { path?: string }).path ?? '')
    if (path.endsWith('agents.md')) return { value: AGENTS }
    if (path.endsWith('blocked.md')) return { value: '1. #579: rename the raw image?' }
    if (path.endsWith('slot.sh')) return { value: SLOT }
    return { value: '' }
  })
  on('process.run', (_, e) => {
    const argv = (e as { argv: string[] }).argv
    const out = (stdout: string, exitCode = 0) => ({ value: { exitCode, stdout, stderr: '', isStdoutTruncated: false, isStderrTruncated: false } })
    if (argv[0].endsWith('remote-run.sh')) {
      probedHosts.push((e as { init?: { env?: Record<string, string> } }).init?.env?.JNEXT_REMOTE_RUN_HOST ?? '')
      return out('', 75)
    }
    if (argv[0] === 'gh' && argv[1] === 'repo') return out('{"owner":{"login":"owner1"}}')
    if (argv[0] === 'gh' && argv[1] === 'api') return out('[{"number":9,"title":"v1.6"},{"number":7,"title":"v1.5"}]')
    if (argv[0] === 'gh' && argv[1] === 'issue')
      return out(JSON.stringify([
        { number: 580, title: 'CI cache', labels: [{ name: 'bug' }], author: { login: 'owner1' } },
        { number: 579, title: 'SD rename', labels: [{ name: 'feature' }], author: { login: 'owner1' } },
        { number: 590, title: 'A user bug', labels: [{ name: 'bug' }], author: { login: 'someone' } },
      ]))
    if (argv[0] === 'gh' && argv[1] === 'run') return out('[]')
    if (argv[0] === 'cat') return out('3.10 2.00 1.00 1/100 1')
    if (argv[0] === 'git') return out('')
    return out('', 75)
  })

  const ui = await $.ui.mount({ ...PANE, surface: 'vscode' })
  expect(await ui.find({ type: 'Text', text: /not gathered yet/ })).toBeDefined()
  await ui.press({ key: 'refresh' })
  await ui.unmount()

  const after = await $.ui.mount({ ...PANE, surface: 'vscode' })
  const text = (await after.findAll({ type: 'Text' })).map(m => m.text).join('\n')
  expect(await after.find({ type: 'Text', text: /^Blocked on you$/ })).toBeDefined()
  expect(text).toContain('#579: rename the raw image?')
  expect(text).toContain('#580 CI cache: implementer impl-580')
  expect(text).toContain('#579 SD rename: plan GO; HELD until #577 lands')
  expect(text).toContain('#590 A user bug')
  expect(await after.find({ type: 'Text', text: /^1\.$/ })).toBeDefined()
  expect(probedHosts).toEqual(['host-a', 'host-b'])
  expect(text).toContain('all lanes busy, or unreachable')
  expect(text).toContain('3.10')
  await after.unmount()
})

test('with nothing in blocked.md the section says Nothing', async ($, on) => {
  on('clock.now', () => ({ value: 1795700000000 }))
  on('session.cwd', () => ({ value: '/work/proj2' }))
  on('env.get', () => ({ value: '/home/u' }))
  on('fs.list', () => ({ value: [{ name: '2026-11-26', kind: 'dir' as const, size: 0, mtimeMs: 0, isLink: false }] }))
  on('fs.read', () => ({ value: '' }))
  on('process.run', (_, e) => {
    const argv = (e as { argv: string[] }).argv
    const stdout = argv[0] === 'gh' ? '[]' : ''
    return { value: { exitCode: 0, stdout, stderr: '', isStdoutTruncated: false, isStderrTruncated: false } }
  })
  const ui = await $.ui.mount({ ...PANE, surface: 'vscode' })
  await ui.press({ key: 'refresh' })
  await ui.unmount()
  const after = await $.ui.mount({ ...PANE, surface: 'vscode' })
  expect(await after.find({ type: 'Text', text: /^Blocked on you$/ })).toBeDefined()
  expect(await after.find({ type: 'Text', text: /^Nothing$/ })).toBeDefined()
  await after.unmount()
})

// Settings derivation: which commands and paths the module asks for, from nothing but the session.
test('the settings are derived from the environment, the repo, the run dir, slot.sh and GitHub', async ($, on) => {
  const listed: string[] = []
  const probed: { host?: string; dir?: string }[] = []
  const issueArgs: string[][] = []
  const read: string[] = []
  on('clock.now', () => ({ value: 1795700000000 }))
  const probeArgv0: string[] = []
  let github = 0
  on('session.cwd', () => ({ value: '/work/wt/gh1/src' }))
  on('env.get', () => ({ value: '/home/pat' }))
  on('fs.list', (_, e) => {
    listed.push(String((e as { path?: string }).path))
    return { value: ['2026-11-25', '2026-11-27', '2026-11-26', 'notes'].map(name => ({ name, kind: 'dir' as const, size: 0, mtimeMs: 0, isLink: false })) }
  })
  on('fs.read', (_, e) => {
    const path = String((e as { path?: string }).path ?? '')
    read.push(path)
    return { value: path.endsWith('slot.sh') ? 'export JNEXT_REMOTE_RUN_HOST=solo JNEXT_REMOTE_RUN_DIR=~/rr/' : '' }
  })
  on('process.run', (_, e) => {
    const { argv, init } = e as { argv: string[]; init?: { env?: Record<string, string> } }
    const env = init?.env
    const out = (stdout: string, exitCode = 0) => ({ value: { exitCode, stdout, stderr: '', isStdoutTruncated: false, isStderrTruncated: false } })
    if (argv[0] === 'git' && argv[2] === '--show-toplevel') return out('/work/wt/gh1\n')
    if (argv[0] === 'git' && argv[1] === 'rev-parse') return out('/work/myproj/.git\n')
    if (argv[0] === 'gh' && argv[1] === 'repo') { github++; return out('{"owner":{"login":"acme"}}') }
    // the number order (5 < 7 < 12) and the version order (v1.5 < v1.6, v1.10 last) disagree
    if (argv[0] === 'gh' && argv[1] === 'api') {
      github++
      return out('[{"number":5,"title":"v1.6"},{"number":7,"title":"v1.5"},{"number":9,"title":"v1.10"},{"number":3,"title":"backlog"}]')
    }
    if (argv[0] === 'gh' && argv[1] === 'issue') {
      issueArgs.push(argv)
      return out(JSON.stringify([
        { number: 5, title: 'Maintainer feature', labels: [{ name: 'feature' }], author: { login: 'acme' } },
        { number: 6, title: 'Outside feature', labels: [{ name: 'feature' }], author: { login: 'other' } },
      ]))
    }
    if (argv[0].endsWith('remote-run.sh')) { probeArgv0.push(argv[0]); probed.push({ host: env?.JNEXT_REMOTE_RUN_HOST ?? '', dir: env?.JNEXT_REMOTE_RUN_DIR ?? '' }); return out('') }
    return out('[]')
  })
  const ui = await $.ui.mount({ ...PANE, surface: 'vscode' })
  await ui.press({ key: 'refresh' })
  await ui.unmount()
  const after = await $.ui.mount({ ...PANE, surface: 'vscode' })
  const text = (await after.findAll({ type: 'Text' })).map(m => m.text).join('\n')
  expect(listed).toContain('/home/pat/tmp/autorun/myproj')
  expect(read).toContain('/home/pat/tmp/autorun/myproj/2026-11-27/slot.sh')
  expect(issueArgs[0]).toContain('v1.5')
  expect(probeArgv0).toEqual(['/work/wt/gh1/.claude/skills/remote-run/remote-run.sh'])
  expect(github).toBe(2)
  expect(probed).toEqual([{ host: 'solo', dir: '~/rr/' }])
  expect(text).toContain('a lane is free')
  // the maintainer's feature (author = repo owner) ranks after the outside one
  expect(text.indexOf('#6 Outside feature')).toBeLessThan(text.indexOf('#5 Maintainer feature'))
  await after.press({ key: 'refresh' })
  expect(github).toBe(2) // the owner and the milestone are asked once per session
  await after.unmount()
})

test('what cannot be derived shows as not configured, without a crash', async ($, on) => {
  on('clock.now', () => ({ value: 1795700000000 }))
  on('session.cwd', () => ({ value: '/work/none' }))
  on('env.get', () => ({ value: undefined }))
  on('fs.list', () => { throw new Error('no such dir') })
  on('fs.read', () => { throw new Error('no such file') })
  on('process.run', () => ({ value: { exitCode: 1, stdout: '', stderr: 'nope', isStdoutTruncated: false, isStderrTruncated: false } }))
  const ui = await $.ui.mount({ ...PANE, surface: 'vscode' })
  await ui.press({ key: 'refresh' })
  await ui.unmount()
  const after = await $.ui.mount({ ...PANE, surface: 'vscode' })
  const text = (await after.findAll({ type: 'Text' })).map(m => m.text).join('\n')
  expect(text).toContain('run directory: not configured')
  expect(text).toContain('milestone: not configured')
  expect(text).toContain('remote hosts: not configured')
  // a failing derivation command is "not configured", never a "Could not read" line
  for (const word of ['rev-parse', 'gh repo', 'gh api']) expect(text).not.toContain(word)
  await after.unmount()
})

test('a busy flag left in state by a reload does not block Refresh', async ($, on) => {
  // What an earlier load stored mid-refresh: isBusy true, and no refresh actually running.
  // Every read of isBusy answers the stale true an earlier load left, until this load writes it.
  let stale = true
  on('state.get', (_, e, next) => {
    if ((e as { key?: string }).key === 'isBusy' && stale) return { value: { value: true, version: 0 } }
    return next(e)
  })
  on('state.set', (_, e, next) => {
    if ((e as { key?: string }).key === 'isBusy') stale = false
    return next(e)
  })
  on('clock.now', () => ({ value: 1795700000000 }))
  on('session.cwd', () => ({ value: '/work/stale' }))
  on('env.get', () => ({ value: '/home/u' }))
  on('fs.list', () => ({ value: [{ name: '2026-11-26', kind: 'dir' as const, size: 0, mtimeMs: 0, isLink: false }] }))
  on('fs.read', () => ({ value: '' }))
  let gathered = 0
  on('process.run', (_, e) => {
    const argv = (e as { argv: string[] }).argv
    if (argv[0] === 'gh' && argv[1] === 'run') gathered += 1
    const stdout = argv[0] === 'gh' ? '[]' : ''
    return { value: { exitCode: 0, stdout, stderr: '', isStdoutTruncated: false, isStderrTruncated: false } }
  })
  const ui = await $.ui.mount({ ...PANE, surface: 'vscode' })
  await ui.press({ key: 'refresh' })
  await ui.unmount()
  expect(gathered).toBe(1)
})

// A world whose `gh run list` (one per gather) counts and then holds for holdMs(n) on the mocked clock.
function world(on: On, sleep: (ms: number) => Promise<void>, holdMs: (n: number) => number) {
  on('session.cwd', () => ({ value: '/work/guard' }))
  on('env.get', () => ({ value: '/home/u' }))
  on('fs.list', () => ({ value: [{ name: '2026-11-26', kind: 'dir' as const, size: 0, mtimeMs: 0, isLink: false }] }))
  on('fs.read', () => ({ value: '' }))
  on('command.register', () => ({ value: { command: 'run-status' } }))
  on('ui.open', () => ({ value: { isPlaced: true } }))
  on('session.start', (_, e) => ({ cwd: e.cwd }))
  const count = { gathered: 0 }
  on('process.run', async (_, e) => {
    const argv = (e as { argv: string[] }).argv
    if (argv[0] === 'gh' && argv[1] === 'run') {
      count.gathered += 1
      const ms = holdMs(count.gathered)
      if (ms > 0) await sleep(ms)
    }
    return { value: { exitCode: 0, stdout: argv[0] === 'gh' ? '[]' : '', stderr: '', isStdoutTruncated: false, isStderrTruncated: false } }
  })
  return count
}

const MIN = 60 * 1000

test('one refresh at a time; released at its end; a lost one stops blocking after 3 minutes', async ($, on) => {
  const clock = mock.clock(on, { now: 1795700000000 })
  // the first gather is lost (held for an hour); later ones return at once
  const c = world(on, ms => clock.sleep(ms), n => (n === 1 ? 60 * MIN : 0))
  await $.session.start({ cwd: '/work/guard', surface: 'vscode', isInteractive: true })
  await clock.settle()
  expect(c.gathered).toBe(1)
  const ui = await $.ui.mount({ ...PANE, surface: 'vscode' })
  await ui.press({ key: 'refresh' })
  await clock.settle()
  expect(c.gathered).toBe(1) // held: no second gather
  await clock.advance(3 * MIN - 1000)
  await ui.press({ key: 'refresh' })
  await clock.settle()
  expect(c.gathered).toBe(1) // STALE_MS - 1 s: still held
  await clock.advance(2000)
  await ui.press({ key: 'refresh' })
  await clock.settle()
  expect(c.gathered).toBe(2) // past STALE_MS: starts, completes
  await ui.press({ key: 'refresh' })
  await clock.settle()
  expect(c.gathered).toBe(3) // released at its end: the next one starts
  await ui.unmount()
})

test('session.start refreshes once, then every 5 minutes', async ($, on) => {
  const clock = mock.clock(on, { now: 1795700000000 })
  const c = world(on, ms => clock.sleep(ms), () => 0)
  await $.session.start({ cwd: '/work/guard', surface: 'vscode', isInteractive: true })
  await clock.settle()
  expect(c.gathered).toBe(1)
  await clock.advance(5 * MIN - 1000)
  expect(c.gathered).toBe(1)
  await clock.advance(1000)
  expect(c.gathered).toBe(2)
})

test('a lost refresh that ends late does not release the live one', async ($, on) => {
  const clock = mock.clock(on, { now: 1795700000000 })
  // the first gather is lost and ends at 6 minutes; the timer's second, at 5, is held for an hour
  const c = world(on, ms => clock.sleep(ms), n => (n === 1 ? 6 * MIN : n === 2 ? 60 * MIN : 0))
  await $.session.start({ cwd: '/work/guard', surface: 'vscode', isInteractive: true })
  await clock.settle()
  expect(c.gathered).toBe(1)
  const ui = await $.ui.mount({ ...PANE, surface: 'vscode' })
  await clock.advance(5 * MIN)
  expect(c.gathered).toBe(2) // the first is stale: the timer starts a second
  await clock.advance(MIN) // the first is released
  await ui.press({ key: 'refresh' })
  await clock.settle()
  expect(c.gathered).toBe(2) // the second still holds the guard
  expect(await ui.find({ type: 'Text', text: 'refreshing...' })).toBeDefined()
  await ui.unmount()
})

test('a lost refresh that ends late does not overwrite a newer report', async ($, on) => {
  const T0 = 1795700000000
  const clock = mock.clock(on, { now: T0 })
  // the first gather is lost and ends at 6 minutes; the timer's second, at 5, returns at once
  const c = world(on, ms => clock.sleep(ms), n => (n === 1 ? 6 * MIN : 0))
  await $.session.start({ cwd: '/work/guard', surface: 'vscode', isInteractive: true })
  await clock.settle()
  await clock.advance(5 * MIN)
  expect(c.gathered).toBe(2)
  await clock.advance(MIN) // the first ends
  const two = (n: number) => String(n).padStart(2, '0')
  const stamp = (at: number) => { const d = new Date(at); return `${d.getFullYear()}-${two(d.getMonth() + 1)}-${two(d.getDate())} ${two(d.getHours())}:${two(d.getMinutes())}` }
  const ui = await $.ui.mount({ ...PANE, surface: 'vscode' })
  expect(await ui.find({ type: 'Text', text: stamp(T0 + 5 * MIN) })).toBeDefined()
  await ui.unmount()
})

// Waiting keeps open work only. `states` answers the one `gh issue list --search` call; null makes it fail.
const WAITING_AGENTS = [
  '| slot | agent | role | issue | worktree | state |',
  '|---|---|---|---|---|---|',
  '| - | - | - | #514 | - | MERGED into epic abc, CLOSED |',
  '| - | - | - | #394 | - | paused |',
  '| - | - | - | #575 #576 | - | two-part fix |',
  '| - | - | - | - | - | epic sync DONE |',
  '| - | - | - | - | - | RTG fix MERGED into epic |',
  '| - | - | - | - | - | awaiting owner call |',
].join('\n')

async function waitingText($: Parameters<Parameters<typeof test>[1]>[0], on: On, cwd: string, states: { number: number; state: string }[] | null) {
  const asks: string[][] = []
  on('clock.now', () => ({ value: 1795700000000 }))
  on('session.cwd', () => ({ value: cwd }))
  on('env.get', () => ({ value: '/home/u' }))
  on('fs.list', () => ({ value: [{ name: '2026-11-26', kind: 'dir' as const, size: 0, mtimeMs: 0, isLink: false }] }))
  on('fs.read', (_, e) => ({ value: String((e as { path?: string }).path ?? '').endsWith('agents.md') ? WAITING_AGENTS : '' }))
  on('process.run', (_, e) => {
    const argv = (e as { argv: string[] }).argv
    const out = (stdout: string, exitCode = 0) => ({ value: { exitCode, stdout, stderr: '', isStdoutTruncated: false, isStderrTruncated: false } })
    if (argv[0] === 'gh' && argv[1] === 'issue' && argv.includes('--search')) {
      asks.push(argv)
      if (states === null) return out('', 1)
      // behave like gh: closed issues only with `--state all`, and `state` only when `--json` asks for it
      const flag = (f: string) => argv[argv.indexOf(f) + 1] ?? ''
      const shown = states.filter(i => flag('--state') === 'all' || i.state !== 'CLOSED')
      const fields = flag('--json').split(',')
      return out(JSON.stringify(shown.map(i => (fields.includes('state') ? i : { number: i.number }))))
    }
    return out(argv[0] === 'gh' ? '[]' : '')
  })
  const ui = await $.ui.mount({ ...PANE, surface: 'vscode' })
  await ui.press({ key: 'refresh' })
  await ui.unmount()
  const after = await $.ui.mount({ ...PANE, surface: 'vscode' })
  const text = (await after.findAll({ type: 'Text' })).map(m => m.text).join('\n')
  await after.unmount()
  return { text, asks }
}

test('Waiting drops a closed numbered row and a finished number-less row', async ($, on) => {
  const { text, asks } = await waitingText($, on, '/work/w1', [{ number: 514, state: 'CLOSED' }, { number: 394, state: 'OPEN' }, { number: 575, state: 'OPEN' }, { number: 576, state: 'CLOSED' }])
  expect(asks.length).toBe(1) // one state query per refresh, for exactly the numbers in the waiting rows
  expect(asks[0]).toContain('514 394 575 576')
  expect(text).not.toContain('#514')
  expect(text).not.toContain('epic sync DONE')
  expect(text).not.toContain('RTG fix MERGED')
})

test('Waiting keeps an open row, a multi-number row with one open issue, and a pending number-less row', async ($, on) => {
  const { text } = await waitingText($, on, '/work/w2', [{ number: 514, state: 'CLOSED' }, { number: 394, state: 'OPEN' }, { number: 575, state: 'OPEN' }, { number: 576, state: 'CLOSED' }])
  expect(text).toContain('#394: paused')
  expect(text).toContain('#575 #576: two-part fix')
  expect(text).toContain('awaiting owner call')
})

test('Waiting drops a multi-number row when all its issues are closed', async ($, on) => {
  const { text } = await waitingText($, on, '/work/w3', [{ number: 575, state: 'CLOSED' }, { number: 576, state: 'CLOSED' }])
  expect(text).not.toContain('two-part fix')
})

test('Waiting keeps every numbered row when gh fails, and says so', async ($, on) => {
  const { text } = await waitingText($, on, '/work/w4', null)
  expect(text).toContain('#514: MERGED into epic abc, CLOSED')
  expect(text).toContain('#394: paused')
  expect(text).toContain('#575 #576: two-part fix')
  expect(text).toContain('gh issue list')
})

test('a run row naming two issues keeps both out of Next', async ($, on) => {
  const AG = ['| slot | agent | role | issue | worktree | state |', '|---|---|---|---|---|---|',
    '| s1 | impl-600 | implementer | #600 #601 | - | working |'].join('\n')
  on('clock.now', () => ({ value: 1795700000000 }))
  on('session.cwd', () => ({ value: '/work/w5' }))
  on('env.get', () => ({ value: '/home/u' }))
  on('fs.list', () => ({ value: [{ name: '2026-11-26', kind: 'dir' as const, size: 0, mtimeMs: 0, isLink: false }] }))
  on('fs.read', (_, e) => ({ value: String((e as { path?: string }).path ?? '').endsWith('agents.md') ? AG : '' }))
  on('process.run', (_, e) => {
    const argv = (e as { argv: string[] }).argv
    const out = (stdout: string, exitCode = 0) => ({ value: { exitCode, stdout, stderr: '', isStdoutTruncated: false, isStderrTruncated: false } })
    if (argv[0] === 'gh' && argv[1] === 'api') return out('[{"number":7,"title":"v1.5"}]')
    if (argv[0] === 'gh' && argv[1] === 'issue')
      return out(JSON.stringify([
        { number: 601, title: 'Second of the pair', labels: [{ name: 'bug' }], author: { login: 'x' } },
        { number: 602, title: 'Unrelated bug', labels: [{ name: 'bug' }], author: { login: 'x' } },
      ]))
    return out(argv[0] === 'gh' ? '[]' : '')
  })
  const ui = await $.ui.mount({ ...PANE, surface: 'vscode' })
  await ui.press({ key: 'refresh' })
  await ui.unmount()
  const after = await $.ui.mount({ ...PANE, surface: 'vscode' })
  const text = (await after.findAll({ type: 'Text' })).map(m => m.text).join('\n')
  expect(text).toContain('#602 Unrelated bug')
  expect(text).not.toContain('#601 Second of the pair')
  await after.unmount()
})

test('a blocked issue is left out of Next, an unblocked one of the same rank stays', async ($, on) => {
  const AG = ['| slot | agent | role | issue | worktree | state |', '|---|---|---|---|---|---|',
    '| s1 | impl-600 | implementer | #600 | - | working |'].join('\n')
  on('clock.now', () => ({ value: 1795700000000 }))
  on('session.cwd', () => ({ value: '/work/w5' }))
  on('env.get', () => ({ value: '/home/u' }))
  on('fs.list', () => ({ value: [{ name: '2026-11-26', kind: 'dir' as const, size: 0, mtimeMs: 0, isLink: false }] }))
  on('fs.read', (_, e) => ({ value: String((e as { path?: string }).path ?? '').endsWith('agents.md') ? AG : '' }))
  on('process.run', (_, e) => {
    const argv = (e as { argv: string[] }).argv
    const out = (stdout: string, exitCode = 0) => ({ value: { exitCode, stdout, stderr: '', isStdoutTruncated: false, isStderrTruncated: false } })
    if (argv[0] === 'gh' && argv[1] === 'api') return out('[{"number":7,"title":"v1.5"}]')
    if (argv[0] === 'gh' && argv[1] === 'issue')
      return out(JSON.stringify([
        { number: 601, title: 'Waiting on owner', labels: [{ name: 'bug' }, { name: 'blocked' }], author: { login: 'x' } },
        { number: 602, title: 'Unrelated bug', labels: [{ name: 'bug' }], author: { login: 'x' } },
        { number: 603, title: 'Unrelated bug', labels: [{ name: 'bug' }], author: { login: 'x' } },
        { number: 604, title: 'Unrelated bug', labels: [{ name: 'bug' }], author: { login: 'x' } },
        { number: 605, title: 'Unrelated bug', labels: [{ name: 'bug' }], author: { login: 'x' } },
        { number: 606, title: 'Unrelated bug', labels: [{ name: 'bug' }], author: { login: 'x' } },
        { number: 607, title: 'Unrelated bug', labels: [{ name: 'bug' }], author: { login: 'x' } },
        { number: 608, title: 'Unrelated bug', labels: [{ name: 'bug' }], author: { login: 'x' } },
        { number: 609, title: 'Unrelated bug', labels: [{ name: 'bug' }], author: { login: 'x' } },
      ]))
    return out(argv[0] === 'gh' ? '[]' : '')
  })
  const ui = await $.ui.mount({ ...PANE, surface: 'vscode' })
  await ui.press({ key: 'refresh' })
  await ui.unmount()
  const after = await $.ui.mount({ ...PANE, surface: 'vscode' })
  const text = (await after.findAll({ type: 'Text' })).map(m => m.text).join('\n')
  expect(text).toContain('#602 Unrelated bug')
  expect(text).toContain('#609 Unrelated bug')
  expect(text).not.toContain('#601 Waiting on owner')
  await after.unmount()
})

// The Remotes table as drawn: the mono table Box, and per row Box its cell Boxes' text and width.
async function tableOf(ui: { findAll: (q: { type: string }) => Promise<{ key: string | undefined; props: Record<string, unknown>; text: string }[]> }) {
  const boxes = await ui.findAll({ type: 'Box' })
  const tables = boxes.filter(b => /^t-\d+$/.test(b.key ?? ''))
  const frames = boxes.filter(b => /^t-\d+-frame$/.test(b.key ?? ''))
  const cells = boxes.filter(b => /^t-\d+-(h|r\d+)-\d+$/.test(b.key ?? ''))
  const rows = new Map<string, { text: string; width: unknown; shrink: unknown; align: unknown; padLeft: unknown }[]>()
  for (const c of cells) {
    const k = (c.key ?? '').replace(/-\d+$/, '')
    rows.set(k, [...(rows.get(k) ?? []), { text: c.text, width: c.props.width, shrink: c.props.flexShrink, align: c.props.justifyContent, padLeft: c.props.paddingLeft }])
  }
  const rule = (await ui.findAll({ type: 'Text' })).find(t => /^\u2500+$/.test(t.text))
  const lines = boxes.filter(b => /^l-\d+$/.test(b.key ?? '')).map(b => ({ key: b.key ?? '', text: b.text }))
  return { lines, tables, frames, rows: [...rows.values()], rule }
}

// The Remotes table: one row for this host, one per remote host, columns Host | Load | Lanes.
async function remotesText(on: On, opts: { ssh: (host: string) => { exitCode: number; stdout: string; stderr?: string }; lanes?: { exitCode: number; stdout: string }; hold?: boolean; reads?: string[]; slot?: string; probeErr?: Record<string, string> }, $: any) {
  const lanesArgv: string[][] = []
  const sshArgv: string[][] = []
  on('clock.now', () => ({ value: 1795700000000 }))
  on('session.cwd', () => ({ value: '/work/proj' }))
  on('env.get', () => ({ value: '/home/u' }))
  on('fs.list', () => ({ value: [{ name: '2026-11-26', kind: 'dir' as const, size: 0, mtimeMs: 0, isLink: false }] }))
  on('fs.read', (_, e) => { const path = String((e as { path?: string }).path ?? ''); opts.reads?.push(path); return { value: path.endsWith('slot.sh') ? (opts.slot ?? SLOT) : '' } })
  on('process.run', (_, e) => {
    const argv = (e as { argv: string[] }).argv
    const out = (r: { exitCode: number; stdout: string; stderr?: string }) => ({ value: { exitCode: r.exitCode, stdout: r.stdout, stderr: r.stderr ?? '', isStdoutTruncated: false, isStderrTruncated: false } })
    if (argv[0] === 'ssh') { sshArgv.push(argv); return out(opts.ssh(argv[argv.indexOf('cat') - 1] ?? '')) }
    if (argv[0] === 'bash') { lanesArgv.push(argv); return out(opts.lanes ?? { exitCode: 0, stdout: `1 2\n${opts.hold ? 'HOLD\n' : ''}` }) }
    if (argv[0].endsWith('remote-run.sh')) {
      const h = (e as { init?: { env?: Record<string, string> } }).init?.env?.JNEXT_REMOTE_RUN_HOST ?? ''
      return out({ exitCode: h === 'host-a' ? 0 : 75, stdout: '', stderr: opts.probeErr?.[h] ?? '' })
    }
    if (argv[0] === 'cat') return out({ exitCode: 0, stdout: '0.50 0.60 0.70 1/100 1' })
    if (argv[0] === 'gh' && argv[1] === 'api') return out({ exitCode: 0, stdout: '[]' })
    return out({ exitCode: 0, stdout: argv[0] === 'gh' ? '[]' : '' })
  })
  const ui = await $.ui.mount({ ...PANE, surface: 'vscode' })
  await ui.press({ key: 'refresh' })
  await ui.unmount()
  const after = await $.ui.mount({ ...PANE, surface: 'vscode' })
  const text = (await after.findAll({ type: 'Text' })).map((m: { text: string }) => m.text).join('\n')
  const table = await tableOf(after)
  const tones = (await after.findAll({ type: 'Text' })).filter((t: { props: Record<string, unknown> }) => t.props.color !== undefined).map((t: { text: string; props: Record<string, unknown> }) => `${t.text}:${String(t.props.color)}`)
  const bold = (await after.findAll({ type: 'Text' })).filter((t: { props: Record<string, unknown> }) => t.props.bold === true).map((t: { text: string }) => `${t.text}:bold`)
  tones.push(...bold)
  await after.unmount()
  return { text, lanesArgv, sshArgv, table, tones }
}

test('Remotes is a Host | Load | Lanes table: this host, then each remote in slot.sh order', async ($, on) => {
  const { text, sshArgv, lanesArgv, table, tones } = await remotesText(on, { ssh: h => ({ exitCode: 0, stdout: h === 'host-a' ? '1.10 2.20 3.30 2/90 5' : '4.40 5.50 6.60 1/50 9' }) }, $)
  const cells = table.rows.map(r => r.map(c => c.text))
  expect(cells).toEqual([
    ['Host', 'Load1', 'Load5', 'Load15', 'Lanes'],
    ['this host', '0.50', '0.60', '0.70', '1 of 2 free'],
    ['host-a', '1.10', '2.20', '3.30', 'a lane is free'],
    ['host-b', '4.40', '5.50', '6.60', 'all lanes busy, or unreachable'],
  ])
  // one mono table Box; fixed, non-shrinking column widths (widest cell + 2) equal in every row; the load columns right-aligned
  expect(table.tables).toHaveLength(1)
  expect(table.tables[0]?.props.mono).toBe(true)

  // no border around the table, and none inside the mono Box (it would start off the grid)
  expect(table.frames).toHaveLength(0)
  expect(table.tables[0]?.props.borderStyle).toBeUndefined()
  expect(table.rule?.props.wrap).toBe('truncate-end')
  expect(tones).toContain('unreachable:error')
  for (const r of table.rows) expect(r.slice(0, 4).map(c => c.width)).toEqual([11, 7, 7, 8])
  for (const r of table.rows) expect(r.slice(0, 4).map(c => c.align)).toEqual([undefined, 'flex-end', 'flex-end', 'flex-end'])
  for (const r of table.rows) expect(r.slice(0, 4).map(c => c.shrink)).toEqual([0, 0, 0, 0])
  // Lanes is set clearly apart from Load15: 3 cells of padding before it, plus the 1 right of the load numbers
  for (const r of table.rows) expect(r[4]?.padLeft).toBe(3)
  expect(tones).toContain('Host:bold')
  // no raw table syntax is drawn
  expect(text).not.toContain('|')
  expect(text).not.toContain('---')
  expect(sshArgv[0]).toEqual(['ssh', '-o', 'BatchMode=yes', '-o', 'ClearAllForwardings=yes', '-o', 'ConnectTimeout=5', 'host-a', 'cat', '/proc/loadavg'])
  expect(sshArgv.map(a => a[7])).toEqual(['host-a', 'host-b'])
  expect(lanesArgv[0]?.[4]).toBe('/home/u/tmp/autorun/proj/2026-11-26/slots')
  expect(text).not.toContain('Could not read')
})

test('an unreachable ssh shows "unreachable" and is recorded as an error', async ($, on) => {
  const { text, table } = await remotesText(on, { ssh: h => (h === 'host-b' ? { exitCode: 255, stdout: '', stderr: 'ssh: connect to host host-b: Connection timed out' } : { exitCode: 0, stdout: '1.00 1.00 1.00 1/1 1' }) }, $)
  expect(table.rows.map(r => r.map(c => c.text))).toEqual([
    ['Host', 'Load1', 'Load5', 'Load15', 'Lanes'],
    ['this host', '0.50', '0.60', '0.70', '1 of 2 free'],
    ['host-a', '1.00', '1.00', '1.00', 'a lane is free'],
    ['host-b', 'unreachable', '', '', 'all lanes busy, or unreachable'],
  ])
  expect(text).toContain('Could not read:')
  expect(text).toContain('ssh host-b cat /proc/loadavg: exit 255 ssh: connect to host host-b: Connection timed out')
})

// The probe prints `probe: N of M lanes free` (remote-side.sh); the driver passes that line on its stderr.
test('a remote host shows the probe\'s count: N of M free, all M lanes busy at 0', async ($, on) => {
  const ssh = () => ({ exitCode: 0, stdout: '1.00 1.00 1.00 1/1 1' })
  const some = await remotesText(on, { ssh, probeErr: { 'host-a': '[remote-run 10:00:00] probe host-a: rc=0 probe: 1 of 2 lanes free', 'host-b': '[remote-run 10:00:00] probe host-b: rc=75 probe: 0 of 2 lanes free' } }, $)
  expect(some.table.rows[2]?.[4]?.text).toBe('1 of 2 free')
  expect(some.table.rows[3]?.[4]?.text).toBe('all 2 lanes busy')
})

test('the lane count parser reads the probe line and nothing else', () => {
  expect(probeLanes('x probe: 2 of 2 lanes free')).toBe('2 of 2 free')
  expect(probeLanes('probe: 0 of 4 lanes free')).toBe('all 4 lanes busy')
  expect(probeLanes('probe: every lane of 2 is busy')).toBeUndefined()
  expect(probeLanes('')).toBeUndefined()
})

test('this host says local builds are off when slot.sh sets JNEXT_SLOT_LOAD_LIMIT=0, and asks nothing of the slots', async ($, on) => {
  const slot = '#!/bin/bash\nexport JNEXT_REMOTE_RUN_HOSTS="host-a" JNEXT_SLOT_LOAD_LIMIT=0\nexec x\n'
  const r = await remotesText(on, { slot, ssh: () => ({ exitCode: 0, stdout: '1.00 1.00 1.00 1/1 1' }) }, $)
  expect(r.table.rows[1]?.[4]?.text).toBe('off (no local builds)')
  expect(r.lanesArgv).toEqual([])
})

test('the slot parser flags only a zero load limit', () => {
  expect(parseSlot('export JNEXT_SLOT_LOAD_LIMIT=0 A=1').localOff).toBe(true)
  expect(parseSlot('export JNEXT_SLOT_LOAD_LIMIT=0\n').localOff).toBe(true)
  expect(parseSlot('export JNEXT_SLOT_LOAD_LIMIT="0"').localOff).toBe(true)
  expect(parseSlot("export JNEXT_SLOT_LOAD_LIMIT='0' A=1").localOff).toBe(true)
  expect(parseSlot('JNEXT_SLOT_LOAD_LIMIT=0').localOff).toBe(true)
  expect(parseSlot('export XJNEXT_SLOT_LOAD_LIMIT=0').localOff).toBeUndefined()
  expect(parseSlot('export JNEXT_SLOT_LOAD_LIMIT=8').localOff).toBeUndefined()
  expect(parseSlot('export JNEXT_SLOT_LOAD_LIMIT=05').localOff).toBeUndefined()
  expect(parseSlot('export JNEXT_REMOTE_RUN_HOST=a').localOff).toBeUndefined()
})

test('the local lanes cell: free count, "held by owner" with HOLD-LOCAL, "-" when unreadable', async ($, on) => {
  const free = await remotesText(on, { ssh: () => ({ exitCode: 0, stdout: '1.00 1.00 1.00 1/1 1' }) }, $)
  expect(free.table.rows[1]?.[4]?.text).toBe('1 of 2 free')
})

test('the local lanes cell says "held by owner" when HOLD-LOCAL exists', async ($, on) => {
  const held = await remotesText(on, { hold: true, ssh: () => ({ exitCode: 0, stdout: '1.00 1.00 1.00 1/1 1' }) }, $)
  expect(held.table.rows[1]?.[4]?.text).toBe('1 of 2 free, held by owner')
  expect(held.tones).toContain('held by owner:warning')
  expect(held.tones).toContain('free:success')
})

test('the local lanes cell is "-" when the slot state cannot be read', async ($, on) => {
  const bad = await remotesText(on, { lanes: { exitCode: 1, stdout: '' }, ssh: () => ({ exitCode: 0, stdout: '1.00 1.00 1.00 1/1 1' }) }, $)
  expect(bad.table.rows[1]?.[4]?.text).toBe('-')
  expect(bad.text).toContain('/slots: lane state unreadable')
})

test('"last admissions" is gone, and the admissions log is never read', async ($, on) => {
  const reads: string[] = []
  const { text } = await remotesText(on, { reads, ssh: () => ({ exitCode: 0, stdout: '1.00 1.00 1.00 1/1 1' }) }, $)
  expect(text).not.toMatch(/admission/i)
  expect(reads.filter(p => p.includes('admissions'))).toEqual([])
})

// The sandbox cannot spawn a shell, so the script is pinned by its text: a released non-blocking flock per slot, never a held one.
test('the lane script tests each slot with a non-blocking flock released at once, and reads HOLD-LOCAL', async () => {
  expect(LOCAL_LANES).toContain('flock -n "$d/slot$i" true')
  expect(LOCAL_LANES).not.toMatch(/flock (?!-n)/)
  expect(LOCAL_LANES).toContain('[ -e "$d/HOLD-LOCAL" ] && echo HOLD')
  expect(LOCAL_LANES).toContain('"$d/NSLOTS"')
})

test('with no remote hosts the table is header + this host, and "not configured" is a list line outside it', async ($, on) => {
  const { table } = await remotesText(on, { slot: '#!/bin/sh\n', ssh: () => ({ exitCode: 0, stdout: '' }) }, $)
  expect(table.rows.map(r => r.map(c => c.text))).toEqual([
    ['Host', 'Load1', 'Load5', 'Load15', 'Lanes'],
    ['this host', '0.50', '0.60', '0.70', '1 of 2 free'],
  ])
  expect(table.tables).toHaveLength(1)
  // an item line (key l-<n>), not a row under the table's t-<n> keys
  expect(table.lines.filter(l => l.text.includes('remote hosts: not configured'))).toHaveLength(1)
  for (const c of table.rows.flat()) expect(c.text).not.toContain('not configured')
})

// Signs in against the real daemon server with the real web/oauth.js and console app requests.
// Only Twitch, Google and the console's capture are faked.
import assert from 'node:assert/strict';
import { execFile, spawn } from 'node:child_process';
import { cpSync, existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { test } from 'node:test';
import { promisify } from 'node:util';
import vm from 'node:vm';

const BIN = resolve(process.env.ORBISCAST_E2E_BIN ?? 'build/e2e');
const TWITCH_URL = 'rtmp://ingest.global-contribute.live-video.net/app/live_42_key';
const KEY_URL = 'rtmp://live.example.com/app/pasted';
let ingest = 'rtmp://a.example.com/live2';

// What Twitch and Google answer, from their device-flow documentation.
const SERVICES = {
  'https://id.twitch.tv/oauth2/device': { device_code: 'd', user_code: 'ABCD', verification_uri: 'https://www.twitch.tv/activate', interval: 0.01, expires_in: 60 },
  'https://id.twitch.tv/oauth2/token': { access_token: 'tw-token', refresh_token: 'tw-refresh' },
  'https://api.twitch.tv/helix/users': { data: [{ id: '42', login: 'web_user' }] },
  'https://api.twitch.tv/helix/streams/key': { data: [{ stream_key: 'live_42_key' }] },
  'https://oauth2.googleapis.com/device/code': { device_code: 'd', user_code: 'EFGH', verification_url: 'https://www.google.com/device', interval: 0.01, expires_in: 60 },
  'https://oauth2.googleapis.com/token': { access_token: 'yt-token' },
  'https://www.googleapis.com/youtube/v3/channels': { items: [{ snippet: { title: 'Web Channel' } }] },
  get 'https://www.googleapis.com/youtube/v3/liveStreams'() {
    return { items: [{ snippet: { title: 'Default stream key' }, cdn: { ingestionType: 'rtmp', ingestionInfo: { ingestionAddress: ingest, streamName: 'yt-key' } } }] };
  },
};

// A console whose data folder starts out as prepare(folder) leaves it.
async function boot(t, prepare = () => {}) {
  const home = mkdtempSync(join(tmpdir(), 'orbiscast-e2e-'));
  const data = join(home, 'data');
  let child, base;
  const stop = () => new Promise((done) => { child.once('exit', done); child.stdin.end(); });
  const start = async () => {
    child = spawn(join(BIN, 'daemon'), ['27620'], { cwd: home, stdio: ['pipe', 'pipe', 'inherit'] });
    const port = await new Promise((ok, fail) => {
      child.stdout.once('data', (line) => ok(Number(line)));
      child.once('exit', (code) => fail(new Error(`daemon exited with ${code}`)));
    });
    base = `http://127.0.0.1:${port}`;
  };
  prepare(data);
  await start();
  t.after(async () => { await stop(); rmSync(home, { recursive: true, force: true }); });

  const post = async (path, body = '') => (await fetch(base + path, { method: 'POST', body })).json();
  const get = async (path) => (await fetch(base + path)).json();
  const text = async (path) => (await fetch(base + path)).text();
  // One open page: oauth.js as the daemon serves it, with the settings it loads on start.
  const page = async (intercept = () => undefined) => {
    const sandbox = {
      setTimeout, clearTimeout,
      fetch: async (url, init) => {
        if (url.startsWith('/')) return intercept(url) ?? fetch(base + url, init);
        const answer = SERVICES[url.split('?')[0]];
        return answer ? Response.json(answer) : new Response('', { status: 404 });
      },
    };
    vm.runInNewContext(await (await fetch(`${base}/oc/oauth.js`)).text(), sandbox);
    const auth = sandbox.OrbisAuth, settings = await get('/oc/settings');
    return {
      settings,
      signIn: async (service) => auth.apply(settings, await auth.signIn(service, () => {})),
      select: (service) => auth.select(settings, service),
      signOut: (service) => auth.signOut(settings, service),
      pasteKey: async (name, url) => {
        assert.deepEqual(await post('/rtmp/config', url), { ok: true });
        await auth.useKey(settings, name);
      },
    };
  };
  return {
    data, get, post, text, page,
    app: (...args) => promisify(execFile)(join(BIN, 'console-app'), [new URL(base).port, ...args]),
    address: () => readFileSync(join(data, 'rtmp.cfg'), 'utf8').trim(),
    restart: async () => { await stop(); await start(); },
  };
}

const CONSOLES = {
  'new console': () => {},
  'console signed in on v01.06': (data) => {
    mkdirSync(data);
    writeFileSync(join(data, 'settings.json'), JSON.stringify({ dest: 'Twitch', twitch: { token: 'old', refresh: 'old', id: '42', login: 'old' } }));
    writeFileSync(join(data, 'rtmp.cfg'), 'rtmp://live.example.com/app/old\n');
  },
  'console where temporary files fail': (data) => {
    for (const name of ['rtmp.cfg', 'rtmp-twitch.cfg', 'rtmp-youtube.cfg', 'settings.json']) mkdirSync(join(data, `${name}.tmp`), { recursive: true });
  },
  'console that stores nothing': (data) => writeFileSync(data, ''),
};

for (const [name, prepare] of Object.entries(CONSOLES)) {
  const stores = name !== 'console that stores nothing';

  test(`${name}: sign in from a web page`, async (t) => {
    const oc = await boot(t, prepare), page = await oc.page();
    await page.signIn('Twitch');
    const saved = await oc.get('/oc/settings');
    assert.equal(saved.dest, 'Twitch');
    assert.equal(saved.twitch.login, 'web_user');
    assert.equal((await oc.get('/rtmp/status')).configured, true);
    if (stores) assert.equal(oc.address(), TWITCH_URL);
    await page.signIn('YouTube');
    assert.deepEqual(Object.keys(await oc.get('/oc/settings')).sort(), ['dest', 'twitch', 'youtube']);
    if (stores) assert.equal(oc.address(), `${ingest}/yt-key`);
  });

  test(`${name}: sign in from the console app`, async (t) => {
    const oc = await boot(t, prepare);
    await oc.app('sign-in', 'Twitch', TWITCH_URL);
    await oc.app('sign-in', 'YouTube', `${ingest}/yt-key`);
    const saved = await oc.get('/oc/settings');
    assert.equal(saved.dest, 'YouTube');
    assert.equal(saved.twitch.login, 'app_user');
    assert.equal(saved.youtube.name, 'App "Channel"');
    assert.equal((await oc.get('/rtmp/status')).configured, true);
  });

  test(`${name}: paste a stream key`, async (t) => {
    const oc = await boot(t, prepare);
    await (await oc.page()).pasteKey('Restream', KEY_URL);
    assert.equal((await oc.get('/oc/settings')).dest, 'Restream');
    await oc.app('key', 'Custom RTMP', KEY_URL);
    assert.equal((await oc.get('/oc/settings')).dest, 'Custom RTMP');
    assert.equal((await oc.get('/rtmp/status')).configured, true);
    if (stores) assert.equal(oc.address(), KEY_URL);
  });

  if (stores) {
    test(`${name}: accounts survive a restart and switching`, async (t) => {
      const oc = await boot(t, prepare);
      await (await oc.page()).signIn('Twitch');
      await oc.app('sign-in', 'YouTube', `${ingest}/yt-key`);
      await oc.restart();
      await (await oc.page()).select('Twitch');
      assert.equal(oc.address(), TWITCH_URL);
      await oc.app('select', 'YouTube');
      assert.equal(oc.address(), `${ingest}/yt-key`);
      await (await oc.page()).signOut('YouTube');
      assert.equal((await oc.get('/oc/settings')).youtube, undefined);
      await assert.rejects(oc.app('select', 'YouTube'));
    });
  }
}

test('storage failures are reported in /rtmp/status', async (t) => {
  const oc = await boot(t, CONSOLES['console that stores nothing']);
  assert.equal((await oc.get('/rtmp/status')).store_error, undefined);
  await (await oc.page()).signIn('Twitch');
  assert.match((await oc.get('/rtmp/status')).store_error, /^settings\.json: open \d+, direct open \d+$/);
});

test('updated pages sign in while the daemon from before the update still runs', async (t) => {
  const oc = await boot(t);
  const page = await oc.page((url) => url.startsWith('/rtmp/account') ? new Response('Unavailable route') : undefined);
  await page.signIn('Twitch');
  assert.equal(oc.address(), TWITCH_URL);
  assert.equal((await oc.get('/oc/settings')).dest, 'Twitch');
});

test('Web Studio as the app installs it has its player', async (t) => {
  const pages = join(BIN, 'generated/pages');
  const ps4 = await boot(t, (data) => cpSync(pages, join(data, 'web'), { recursive: true }));
  // Only the installed copy has this, so the daemon can't pass by answering with its built-in page.
  writeFileSync(join(ps4.data, 'web/index.html'), readFileSync(join(pages, 'index.html'), 'utf8') + '<!-- installed -->');
  const html = await ps4.text('/');
  assert.match(html, /<!-- installed -->$/);
  const scripts = [...html.matchAll(/<script>([\s\S]*?)<\/script>/g)].map((m) => m[1]);
  const player = scripts.find((s) => s.includes('window.pbsMux='));
  const sandbox = { window: {} };
  vm.runInNewContext(player, sandbox);
  assert.equal(typeof sandbox.window.pbsMux.init, 'function');
  assert.ok(!html.includes('/*PBS_'), 'every script is filled in');
});

test('an address that is not RTMP is refused', async (t) => {
  const oc = await boot(t);
  assert.deepEqual(await oc.post('/rtmp/config', 'https://example.com/key'), { ok: false });
  await assert.rejects(oc.app('key', 'Custom RTMP', 'not an address'));
  assert.equal(existsSync(join(oc.data, 'rtmp.cfg')), false);
});

for (const name of ['new console', 'console that stores nothing']) {
  test(`${name}: go live after signing in`, { timeout: 20000 }, async (t) => {
    let received = Buffer.alloc(0), connected;
    const connect = new Promise((done) => { connected = done; });
    const server = createServer((socket) => {
      let greeted = false;
      socket.on('error', () => {});
      socket.on('data', (chunk) => {
        received = Buffer.concat([received, chunk]);
        if (!greeted && received.length >= 1537) {
          greeted = true;
          socket.write(Buffer.concat([Buffer.from([3]), Buffer.alloc(1536), received.subarray(1, 1537)]));
        }
        if (received.includes('live2')) connected();
      });
      t.after(() => socket.destroy());
    });
    await new Promise((ready) => server.listen(0, '127.0.0.1', ready));
    t.after(() => server.close());
    const before = ingest;
    ingest = `rtmp://127.0.0.1:${server.address().port}/live2`;
    t.after(() => { ingest = before; });

    const oc = await boot(t, CONSOLES[name]);
    await (await oc.page()).signIn('YouTube');
    assert.deepEqual(await oc.post('/rtmp/start'), { ok: true });
    await connect;
    assert.equal((await oc.get('/rtmp/status')).live_host, '127.0.0.1');
  });
}

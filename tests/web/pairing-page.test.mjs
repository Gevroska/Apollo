import assert from 'node:assert/strict';
import { createServer } from 'node:http';
import { readFile } from 'node:fs/promises';
import { extname, join, resolve, sep } from 'node:path';
import { createRequire } from 'node:module';
import { test } from 'node:test';

const require = createRequire(import.meta.url);
const { chromium } = require(process.env.APOLLO_PLAYWRIGHT || 'playwright-core');
const webRoot = resolve(process.env.APOLLO_WEB_ROOT || 'build/assets/web');
const requests = ['First test device', 'Second test device'].map((name, index) => ({
  name, token: String(index + 1).repeat(64), source: `192.0.2.${index + 1}`,
  fingerprint: String(index + 1).repeat(64), expires_in: 120,
  notification_id: ['A', 'B'][index].repeat(64),
}));

test('the packaged pairing page opens both tabs and submits the selected request', { timeout: 45_000 }, async () => {
  const approvals = [];
  const otpRequests = [];
  let holdOtp;
  let releaseOtp;
  let pending = [];
  let refreshCount = 0;
  const server = createServer(async (req, res) => {
    try {
      const { pathname } = new URL(req.url, 'http://127.0.0.1');
      if (pathname.startsWith('/api/')) {
        if (pathname === '/api/pairing/requests') refreshCount++;
        const responses = {
          '/api/configLocale': { locale: 'en' },
          '/api/clients/list': { status: true, named_certs: [{ name: 'Existing device', uuid: 'fixture', perm: 0 }] },
          '/api/pairing/requests': { status: true, requests: pending },
          '/api/pin': { status: true },
          '/api/otp': { status: true, otp: '4321', name: 'Apollo test host', ip: '192.0.2.10' },
        };
        if (req.method === 'POST') {
          let body = '';
          for await (const chunk of req) body += chunk;
          if (pathname === '/api/pin') approvals.push(JSON.parse(body));
          if (pathname === '/api/otp') {
            otpRequests.push(JSON.parse(body));
            if (holdOtp) await holdOtp;
          }
        }
        if (!Object.hasOwn(responses, pathname)) throw new Error('Unexpected API request');
        res.writeHead(200, { 'Content-Type': 'application/json' });
        return res.end(JSON.stringify(responses[pathname]));
      }

      const file = resolve(webRoot, pathname === '/pin' ? 'pin.html' : pathname.slice(1));
      if (!file.startsWith(webRoot + sep)) throw new Error('Invalid asset path');
      const data = await readFile(file);
      const types = { '.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css' };
      res.writeHead(200, { 'Content-Type': types[extname(file)] || 'application/octet-stream' });
      res.end(data);
    } catch {
      res.writeHead(404).end();
    }
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  try {
    const browser = await chromium.launch({ channel: 'msedge' });
    try {
      const page = await browser.newPage();
      await page.clock.install();
      page.setDefaultTimeout(7_500);
      const errors = [];
      page.on('pageerror', error => errors.push(error.message));
      // The fixture only needs the locally packaged assets and mocked API.
      const origin = `http://127.0.0.1:${server.address().port}`;
      await page.route('**/*', route => new URL(route.request().url()).origin === origin ? route.continue() : route.abort());
      try {
        await page.goto(`${origin}/pin`);
        await page.getByPlaceholder('One Time Passphrase').fill('Test1234');
        await page.getByRole('button', { name: 'Generate PIN' }).click();
        await page.getByRole('heading', { name: '4321' }).waitFor({ state: 'visible' });
        assert.deepEqual(otpRequests, [{ passphrase: 'Test1234', deviceName: '' }]);

        // A slow replacement must survive the original OTP's expiry.
        await page.clock.fastForward(175000);
        holdOtp = new Promise(resolve => { releaseOtp = resolve; });
        await page.getByPlaceholder('One Time Passphrase').fill('Replaced1234');
        const replacing = page.waitForRequest(request => request.url().endsWith('/api/otp'));
        await page.getByRole('button', { name: 'Generate PIN' }).click();
        await replacing;
        await page.getByRole('heading', { name: '4321' }).waitFor({ state: 'hidden' });
        await page.clock.fastForward(6000);
        releaseOtp();
        await page.getByRole('heading', { name: '4321' }).waitFor();
        assert.equal(await page.getByPlaceholder('One Time Passphrase').inputValue(), 'Replaced1234');

        await page.getByRole('link', { name: 'PIN Pairing' }).click();
        const submit = page.getByRole('button', { name: 'Submit PIN to selected request' });
        await submit.waitFor({ state: 'visible' });
        assert.equal(await submit.isEnabled(), false);
        await page.getByText('No pending PIN requests.', { exact: false }).waitFor();
        pending = requests;
        const name = page.getByLabel('Optional device name');
        await page.getByRole('radio', { name: /First test device/ }).check();
        await name.fill('First device alias');
        await page.getByRole('radio', { name: /Second test device/ }).check();
        assert.equal(await name.inputValue(), '');
        const pin = page.getByLabel('PIN shown on the selected device');
        await pin.fill('1234');
        const before = refreshCount;
        await page.waitForResponse(response => response.url().endsWith('/api/pairing/requests'));
        assert.ok(refreshCount > before);
        assert.equal(await pin.inputValue(), '1234');
        await submit.click();
        await page.getByRole('status').filter({ hasText: 'PIN submitted' }).waitFor({ state: 'visible' });
        assert.deepEqual(approvals, [{ token: requests[1].token, pin: '1234', name: '' }]);

        await page.getByRole('link', { name: 'OTP Pairing' }).click();
        await page.getByPlaceholder('One Time Passphrase').fill('Test1234');
        await page.getByRole('button', { name: 'Generate PIN' }).click();
        await page.getByRole('heading', { name: '4321' }).waitFor();
        await page.clock.fastForward(120000);
        await page.getByText('Existing device', { exact: true }).waitFor();
        await page.evaluate(id => { location.hash = `PIN?request=${id}`; }, requests[1].notification_id);
        await page.waitForFunction(() => document.activeElement?.id === 'pairing-pin');
        await pin.fill('5678');
        await name.fill('Second device alias');
        await page.clock.fastForward(61000);
        await page.getByRole('button', { name: 'Refresh requests' }).click();
        assert.equal(await page.getByRole('radio', { name: /Second test device/ }).isChecked(), true);
        assert.equal(await pin.inputValue(), '5678');
        assert.equal(await name.inputValue(), 'Second device alias');
        assert.equal(await page.getByText('Existing device', { exact: true }).isVisible(), true);
        assert.equal(approvals.length, 1);

        // A response arriving after notification navigation must not restore the OTP.
        await page.getByRole('link', { name: 'OTP Pairing' }).click();
        await page.getByPlaceholder('One Time Passphrase').fill('Delayed1234');
        holdOtp = new Promise(resolve => { releaseOtp = resolve; });
        const delayed = page.waitForRequest(request => request.url().endsWith('/api/otp'));
        await page.getByRole('button', { name: 'Generate PIN' }).click();
        await delayed;
        await page.evaluate(id => { location.hash = `PIN?request=${id}`; }, requests[0].notification_id);
        await page.waitForFunction(() => document.activeElement?.id === 'pairing-pin');
        await pin.fill('1234');
        await name.fill('First device alias');
        const completed = page.waitForResponse(response => response.url().endsWith('/api/otp'));
        releaseOtp();
        await (await completed).finished();
        await page.clock.fastForward(181000);
        assert.equal(await page.getByRole('radio', { name: /First test device/ }).isChecked(), true);
        assert.equal(await pin.inputValue(), '1234');
        assert.equal(await name.inputValue(), 'First device alias');
        assert.equal(await page.getByText('Existing device', { exact: true }).isVisible(), true);

        // Force a new document so this covers opening a PIN deep link directly.
        await page.goto('about:blank');
        await page.goto(`${origin}/pin#PIN?request=${requests[1].notification_id}`);
        await page.getByRole('heading', { name: 'Approve a pairing request' }).waitFor({ state: 'visible' });
        await page.waitForFunction(() => document.activeElement?.id === 'pairing-pin');
        assert.equal(await page.getByRole('radio', { name: /First test device/ }).isChecked(), false);
        assert.equal(await page.getByRole('radio', { name: /Second test device/ }).isChecked(), true);
        assert.equal(new URL(page.url()).hash, '#PIN');
        assert.equal(approvals.length, 1);
        await page.getByRole('radio', { name: /First test device/ }).check();
        await pin.fill('5678');
        await page.evaluate(id => { location.hash = `PIN?request=${id}`; }, requests[1].notification_id);
        await page.waitForFunction(() => document.activeElement?.id === 'pairing-pin');
        assert.equal(await page.getByRole('radio', { name: /Second test device/ }).isChecked(), true);
        assert.equal(await pin.inputValue(), '');
        await page.evaluate(id => { location.hash = `PIN?request=${id}`; }, 'C'.repeat(64));
        await page.getByText('This pairing request is no longer pending.', { exact: false }).waitFor();
        assert.equal(await pin.isEnabled(), false);
      } finally {
        releaseOtp?.();
        assert.deepEqual(errors, [], 'The browser must mount the pairing page without runtime errors');
      }
    } finally {
      await browser.close();
    }
  } finally {
    await new Promise(resolve => server.close(resolve));
  }
});

test('the packaged dashboard downloads from the fork and only checks betas on opt-in', { timeout: 30000 }, async () => {
  const browser = await chromium.launch({ channel: 'msedge' });
  const origin = 'http://127.0.0.1:12349';
  const api = 'https://api.github.com/repos/Gevroska/Apollo/releases';
  const release = (tag, prerelease) => ({
    tag_name: tag, prerelease,
    assets: [{ browser_download_url: `https://github.com/Gevroska/Apollo/releases/download/${tag}/Apollo-${tag.slice(1)}.exe` }]
  });
  const stable = release('v0.4.7', false);
  const beta = release('v0.4.7.1-beta.3', true);
  try {
    for (const enabled of [false, true]) {
      const page = await browser.newPage();
      const calls = [];
      await page.route('**/*', route => {
        const url = route.request().url();
        const { origin: host, pathname } = new URL(url);
        if (url === api || url === api + '/latest') {
          calls.push(url);
          return route.fulfill({ json: url === api ? [beta, stable] : stable, headers: { 'Access-Control-Allow-Origin': origin } });
        }
        if (host !== origin) return route.abort();
        if (pathname === '/api/configLocale') return route.fulfill({ json: { locale: 'en' } });
        if (pathname === '/api/config') return route.fulfill({ json: {
          platform: 'windows', version: '0.4.6', notify_pre_releases: enabled ? 'enabled' : 'disabled'
        } });
        if (pathname === '/api/logs') return route.fulfill({ body: '' });
        return route.fulfill({ path: join(webRoot, pathname === '/' ? 'index.html' : pathname) });
      });
      await page.goto(origin, { waitUntil: 'networkidle' });
      const links = await page.locator('.alert-warning a').evaluateAll(nodes => nodes.map(node => node.href));
      assert.deepEqual(calls, enabled ? [api + '/latest', api] : [api + '/latest']);
      assert.deepEqual(links, (enabled ? [beta, stable] : [stable]).map(r => r.assets[0].browser_download_url));
      await page.close();
    }
  } finally {
    await browser.close();
  }
});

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
  let pending = [];
  let refreshCount = 0;
  const server = createServer(async (req, res) => {
    try {
      const { pathname } = new URL(req.url, 'http://127.0.0.1');
      if (pathname.startsWith('/api/')) {
        if (pathname === '/api/pairing/requests') refreshCount++;
        const responses = {
          '/api/configLocale': { locale: 'en' },
          '/api/clients/list': { status: true, named_certs: [] },
          '/api/pairing/requests': { status: true, requests: pending },
          '/api/pin': { status: true },
          '/api/otp': { status: true, otp: '4321', name: 'Apollo test host', ip: '192.0.2.10' },
        };
        if (req.method === 'POST') {
          let body = '';
          for await (const chunk of req) body += chunk;
          if (pathname === '/api/pin') approvals.push(JSON.parse(body));
          if (pathname === '/api/otp') otpRequests.push(JSON.parse(body));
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

        await page.getByRole('link', { name: 'PIN Pairing' }).click();
        const submit = page.getByRole('button', { name: 'Submit PIN to selected request' });
        await submit.waitFor({ state: 'visible' });
        assert.equal(await submit.isEnabled(), false);
        await page.getByText('No pending PIN requests.', { exact: false }).waitFor();
        pending = requests;
        await page.getByRole('radio', { name: /Second test device/ }).check();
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
        await page.getByPlaceholder('One Time Passphrase').waitFor({ state: 'visible' });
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
        assert.deepEqual(errors, [], 'The browser must mount the pairing page without runtime errors');
      }
    } finally {
      await browser.close();
    }
  } finally {
    await new Promise(resolve => server.close(resolve));
  }
});

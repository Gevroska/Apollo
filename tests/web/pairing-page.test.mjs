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
}));

test('the packaged pairing page opens both tabs and submits the selected request', { timeout: 45_000 }, async () => {
  const approvals = [];
  const otpRequests = [];
  const server = createServer(async (req, res) => {
    try {
      const { pathname } = new URL(req.url, 'http://127.0.0.1');
      if (pathname.startsWith('/api/')) {
        const responses = {
          '/api/configLocale': { locale: 'en' },
          '/api/clients/list': { status: true, named_certs: [] },
          '/api/pairing/requests': { status: true, requests },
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
        await page.getByRole('radio', { name: /Second test device/ }).check();
        await page.getByLabel('PIN shown on the selected device').fill('1234');
        await submit.click();
        await page.getByRole('status').filter({ hasText: 'PIN submitted' }).waitFor({ state: 'visible' });
        assert.deepEqual(approvals, [{ token: requests[1].token, pin: '1234', name: '' }]);

        await page.getByRole('link', { name: 'OTP Pairing' }).click();
        await page.getByPlaceholder('One Time Passphrase').waitFor({ state: 'visible' });
        // Force a new document so this covers opening a PIN deep link directly.
        await page.goto('about:blank');
        await page.goto(`${origin}/pin#PIN`);
        await page.getByRole('heading', { name: 'Approve a pairing request' }).waitFor({ state: 'visible' });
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

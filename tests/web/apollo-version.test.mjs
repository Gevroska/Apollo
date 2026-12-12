import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { test } from 'node:test';

const source = await readFile(new URL('../../src_assets/common/assets/web/apollo_version.js', import.meta.url));
const { default: ApolloVersion, releasesApi } = await import(`data:text/javascript;base64,${source.toString('base64')}`);
const version = value => new ApolloVersion(null, value);

test('Windows downloads the matching stable or beta installer from Gevroska/Apollo', () => {
  assert.equal(releasesApi, 'https://api.github.com/repos/Gevroska/Apollo/releases');
  const releases = 'https://github.com/Gevroska/Apollo/releases';
  for (const tag of ['v0.4.7', 'v0.4.7.1-beta.2']) {
    const installer = `${releases}/download/${tag}/Apollo-${tag.slice(1)}.exe`;
    const release = { tag_name: tag, assets: [{ browser_download_url: installer.replace('Apollo-', 'Other-') }] };
    const update = new ApolloVersion(release);
    assert.equal(update.downloadUrl('windows'), `${releases}/tag/${tag}`);
    release.assets.push({ browser_download_url: installer });
    assert.equal(update.downloadUrl('windows'), installer);
    assert.equal(update.downloadUrl('linux'), `${releases}/tag/${tag}`);
  }
});

test('the fourth numeric version component and beta sequence are ordered separately', () => {
  assert.equal(version('0.4.7.1-beta.1').isGreater('v0.4.7-beta.4', true), true);
  assert.equal(version('0.4.7.1-beta.2').isGreater('0.4.7.1-beta.1', true), true);
  assert.equal(version('0.4.7.1-beta.1').isGreater('0.4.7.1-beta.2', true), false);
  assert.equal(version('0.4.7.1').isGreater('0.4.7.1-beta.1', true), true);
  assert.equal(version('0.4.7.0').isGreater('0.4.7', true), false);
  assert.equal(version('0.4.7.14845253').isGreater('0.4.7', true), false);
  assert.equal(version('0.4.7.1abcd23').isGreater('0.4.7', true), false);
});

test('the prerelease warning follows the installed version even without release data', () => {
  assert.equal(version('0.4.7.1-beta.1').isPrerelease, true);
  assert.equal(version('0.4.7-beta.4').isPrerelease, true);
  assert.equal(version('0.4.7.1').isPrerelease, false);
  assert.equal(version('0.4.7-hotfix').isPrerelease, false);
});

import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { test } from 'node:test';

const source = await readFile(new URL('../../src_assets/common/assets/web/apollo_version.js', import.meta.url));
const { default: ApolloVersion } = await import(`data:text/javascript;base64,${source.toString('base64')}`);
const version = value => new ApolloVersion(null, value);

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

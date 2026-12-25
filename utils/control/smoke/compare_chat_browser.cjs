'use strict';

// Use only with the disposable fixtures in the direct chat comparison.
// Pass two signed-in Playwright pages on the respective chat directories.
// change(status) updates only Dualamber in both databases. The harness must
// restore the original value (80) on exit, including after failed assertions.

const expect = loc => ({
  async toHaveValue(value) {
    await loc.waitFor();
    for (let i = 0; i < 60; i++) {
      if (await loc.inputValue() === value) return;
      await loc.page().waitForTimeout(100);
    }
    throw Error('value mismatch');
  }
});
const assert = require('node:assert/strict');
const { isDeepStrictEqual } = require('node:util');

async function compareUI(hs, sp) {

  const apps = {
    sp: {
      page: sp,
      search: sp.locator('#chat-administration-search'),
      name: sp.getByPlaceholder('NewPlayers'),
      owner: sp.locator('#chat-channel-owner'),
      status: sp.locator('#chat-channel-status'),
      async open() {
        await this.search.fill('Dual');
        await sp.locator('.spire-editor-directory-row').filter({
          has: sp.locator('.spire-editor-directory-name', { hasText: /^\s*Dualamber\s*$/ }),
        }).click();
      },
      async pickOwner() {
        await sp.locator('.operational-owner-field').getByRole('button', { name: /Find/ }).click();
        await sp.getByPlaceholder('Character, account, or ID…').fill('Dualtester');
        await sp.locator('.operational-lookup-result').filter({hasText:'Dualtester'}).click();
      },
    },
    hs: {
      page: hs,
      search: hs.getByLabel('Search chat'),
      name: hs.getByRole('textbox', { name: /^(Channel )?name/i }),
      owner: hs.getByRole('textbox', { name: /^Owner(?! search)/i }),
      status: hs.getByLabel('Status preset'),
      async open() {
        await this.search.fill('Dual');
        await hs.getByRole('button', { name: 'Search', exact: true }).click();
        await hs.getByRole('row')
          .filter({ has: hs.getByRole('cell', { name: 'Dualamber', exact: true }) })
          .getByRole('button', { name: /^Edit/ }).click();
      },
      async pickOwner() {

        const input = hs.getByRole('searchbox', { name: /owner|character/i });
        await input.fill('Dualtester');
        await hs.getByRole('button',{name:'Find owner',exact:true}).click();
        await hs.getByRole('button', { name: /\bDualtester\b/ }).click();

      },
    },
  };

  const read = async app => ({
    name: await app.name.inputValue(),
    owner: await app.owner.inputValue(),
    minstatus: await app.status.inputValue(),
  });
  const open = async app => {
    await app.open();
    await expect(app.name).toHaveValue('Dualamber');
    return read(app);
  };

  const result = {};
  for (const [label, app] of Object.entries(apps)) {
    result[label] = { before: await open(app) };
    console.log(`${label}: opened`);
  }
  assert(isDeepStrictEqual(result.hs.before, result.sp.before), 'original fields differ');

  for (const [label, app] of Object.entries(apps)) {
    await app.pickOwner();
    await expect(app.owner).toHaveValue('Dualtester');
    await app.status.selectOption({index:await app.status.locator('option').evaluateAll(opts=>opts.findIndex(o=>o.value==='80'))});
    await expect(app.status).toHaveValue('80');
    result[label].edits = await read(app);
    console.log(`${label}: edited`);
  }
  assert(isDeepStrictEqual(result.hs.edits, result.sp.edits), 'edited fields differ');

  for (const [label, app] of Object.entries(apps)) {
    if(label==='hs') await hs.getByRole('button',{name:'Reload record'}).click();
    else await app.page.reload();
    await expect(app.name).toHaveValue('Dualamber');
    const after=await read(app);
    assert(isDeepStrictEqual(after, result[label].before), `${label}: stored fields changed`);
    console.log(`${label}: unchanged after reload`);
  }

  return result;
}

async function compareConflict(hs, sp, change) {
  const REASON = 'Synthetic conflict check';

  const hsStatus = hs.getByLabel('Minimum status',{exact:true});
  const hsReason = hs.getByLabel('Reason',{exact:true});
  const hsSave = hs.getByRole('button', { name: /^save\b/i });

  const spStatus = sp.locator('#chat-channel-status');
  const spReason = sp.locator('#chat-administration-reason');
  const spSave = sp.getByTestId('chat-administration-save');

  const hsConflict = hs.locator('.notice[role="alert"]');
  const spConflict = sp.locator('.operational-conflict__actions');

  const hsApi = { method: 'POST', path: /\/api\/v1\/chat$/ };
  const spApi = { method: 'PATCH', path: /\/api\/v1\/chat-administration\/channel\/[^/]+$/ };
  const matches = (request, api) =>
    request.method() === api.method && api.path.test(new URL(request.url()).pathname);

  let hsWrites = 0;
  let spWrites = 0;
  const countHs = (request) => { if (matches(request, hsApi)) hsWrites++; };
  const countSp = (request) => { if (matches(request, spApi)) spWrites++; };

  const step = (label) => console.log(label);
  const check = (ok, label) => { if (!ok) throw new Error(label); };

  async function until(label, predicate) {
    const end = Date.now() + 10000;
    do {
      if (await predicate()) return;
      await new Promise((resolve) => setTimeout(resolve, 100));
    } while (Date.now() < end);
    throw new Error(label);
  }

  const expectForm = (label, status, reason, value, text) =>
    until(label, async () =>
      (await status.inputValue()) === value && (await reason.inputValue()) === text);

  async function fillForm(status, reason) {
    const tag = await status.evaluate((element) => element.tagName);
    if (tag === 'SELECT') await status.selectOption('100');
    else await status.fill('100');
    await reason.fill(REASON);
  }

  async function saveConflict(page, button, api, label) {
    const [response] = await Promise.all([
      page.waitForResponse((r) => matches(r.request(), api), { timeout: 15000 }),
      button.click(),
    ]);
    check(response.status() === 409, label);
  }

  async function saveHs(label) {
    let confirms = 0;
    const onDialog = async (dialog) => {
      if (dialog.type() === 'confirm' && confirms === 0) {
        confirms++;
        await dialog.accept();
      } else {
        await dialog.dismiss();
      }
    };
    hs.on('dialog', onDialog);
    try {
      await saveConflict(hs, hsSave, hsApi, label);
      check(confirms === 1, label);
    } finally {
      hs.off('dialog', onDialog);
    }
  }

  hs.on('request', countHs);
  sp.on('request', countSp);
  try {
    step('initial 80');
    await until('initial 80', async () =>
      (await hsStatus.inputValue()) === '80' && (await spStatus.inputValue()) === '80');

    step('draft 100');
    await fillForm(hsStatus, hsReason);
    await fillForm(spStatus, spReason);

    step('external change 95');
    await change(95);

    step('first save conflict');
    await saveHs('HS first save conflict');
    await saveConflict(sp, spSave, spApi, 'Spire first save conflict');

    step('keep draft');
    await hsConflict.getByRole('button', { name: 'Keep draft', exact: true }).click();
    await hsConflict.waitFor({ state: 'hidden' });
    await expectForm('HS draft retained', hsStatus, hsReason, '100', REASON);
    await spConflict.locator('button').filter({hasText:'Keep draft'}).click();
    await spConflict.waitFor({ state: 'hidden' });
    await expectForm('Spire draft retained', spStatus, spReason, '100', REASON);
    check(hsWrites === 1 && spWrites === 1, 'no automatic write after keep draft');

    step('external change 90');
    await change(90);

    step('second save conflict');
    await saveHs('HS second save conflict');
    await saveConflict(sp, spSave, spApi, 'Spire second save conflict');

    step('load current');
    await spConflict.locator('button').filter({hasText:'Reload current'}).click();
    await spConflict.waitFor({ state: 'hidden' });
    await hsConflict.getByRole('button', { name: 'Use current', exact: true }).click();
    await hsConflict.waitFor({ state: 'hidden' });
    await expectForm('Spire current 90', spStatus, spReason, '90', '');
    await expectForm('HS current 90', hsStatus, hsReason, '90', '');
    check(hsWrites === 2 && spWrites === 2, 'no automatic write after loading current');

    step('complete');
  } finally {
    hs.off('request', countHs);
    sp.off('request', countSp);
  }
};

async function compareRefresh(hs, sp) {
  const writes = [];
  const observe = request => {
    if (['POST', 'PUT', 'PATCH', 'DELETE'].includes(request.method())) {
      writes.push(`${request.method()} ${new URL(request.url()).pathname}`);
    }
  };
  const pages = [hs, sp];
  pages.forEach(page => page.on('request', observe));

  const hsSearch = hs.getByLabel('Search chat');
  const spSearch = sp.locator('#chat-administration-search');

  const checkSearch = async () => {
    for (const [name, input] of [['HS', hsSearch], ['Beta', spSearch]]) {
      const value = await input.inputValue();
      if (value !== 'Dual') throw new Error(`${name}: expected search Dual, got ${value}`);
    }
  };

  const reload = async (page, button) => {
    const [response] = await Promise.all([
      page.waitForResponse(res =>
        res.request().method() === 'GET' &&
        ['fetch', 'xhr'].includes(res.request().resourceType()) &&
        new URL(res.url()).searchParams.get('q') === 'Dual'),
      button.click(),
    ]);
    if (!response.ok()) throw new Error(`Reload failed: ${response.status()}`);
    const error = await response.finished();
    if (error) throw error;
  };

  const waitEnabled = async button => {
    const handle = await button.elementHandle();
    await handle.waitForElementState('enabled');
  };

  try {
    // HS: Cancel auto-loads, then refresh explicitly.
    await reload(hs, hs.getByRole('button', { name: 'Cancel', exact: true }));
    const hsRefresh = hs.getByRole('button', { name: 'Refresh directory', exact: true });
    await reload(hs, hsRefresh);
    await waitEnabled(hsRefresh);

    // Beta: refresh in the directory.
    const spRefresh = sp.locator('.spire-editor-directory-meta')
      .locator('button').filter({hasText:'Refresh'});
    await reload(sp, spRefresh);
    await waitEnabled(spRefresh);

    const exactName = /^\s*Dualamber\s*$/;

    await hs.locator('table tbody tr')
      .filter({ has: hs.locator('td:nth-child(2)', { hasText: exactName }) })
      .filter({ has: hs.locator('td:nth-child(4)', { hasText: /^\s*90\s*\(EQ Support\)\s*$/ }) })
      .waitFor();

    await sp.getByTestId('chat-administration-directory')
      .locator('button.spire-editor-directory-row')
      .filter({ has: sp.locator('.spire-editor-directory-name', { hasText: exactName }) })
      .filter({ has: sp.locator('.operational-badge', { hasText: /^\s*status 90\+\s*$/ }) })
      .filter({ has: sp.locator('.spire-editor-directory-detail', { hasText: 'EQ Support' }) })
      .waitFor();

    await checkSearch();
  } finally {
    pages.forEach(page => page.off('request', observe));
    if (writes.length) throw new Error(`Unexpected writes: ${writes.join(', ')}`);
  }
}

module.exports = { compareUI, compareConflict, compareRefresh };

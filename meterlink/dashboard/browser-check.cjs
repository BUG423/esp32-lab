// Live browser acceptance; token stays in memory and is redacted from failures.
const fs = require('fs');
const path = require('path');
const assert = require('node:assert/strict');
const { chromium } = require(process.env.PLAYWRIGHT_MODULE || 'playwright');
const token = fs.readFileSync(process.env.METERLINK_VIEW_KEY, 'utf8').trim();
const base = process.env.METERLINK_URL || 'http://8.138.246.166/meterlink/';
const output = process.env.METERLINK_QA_OUTPUT;
const scrub = value => String(value).replaceAll(token, '[redacted]');
(async () => {
  fs.mkdirSync(output, {recursive:true});
  const browser = await chromium.launch({headless:true, executablePath:process.env.CHROMIUM_PATH,
    args:['--no-sandbox']});
  const errors = [], report = {};
  function observe(page) {page.on('pageerror', e=>errors.push(scrub(e.message)));}
  async function loaded(page) {
    await page.waitForFunction(()=>document.querySelector('#current-count').textContent !== '—', {timeout:20000});
    assert.equal(await page.locator('#access-dialog').evaluate(x=>x.open), false);
  }
  try {
    const desktop = await browser.newContext({viewport:{width:1440,height:1000},acceptDownloads:true});
    const page = await desktop.newPage(); observe(page);
    if(process.env.METERLINK_TEST_SLOW_RESPONSE==='1') {
      let apiRequests=0;
      await page.route('**/api/dashboard**', async route=>{
        apiRequests++;
        if(apiRequests===1){const response=await route.fetch();await new Promise(resolve=>setTimeout(resolve,6000));await route.fulfill({response});}
        else await route.continue();
      });
      report.slow_response_check=()=>apiRequests;
    }
    await page.goto(base+'#token='+encodeURIComponent(token), {waitUntil:'networkidle',timeout:25000});
    await loaded(page);
    if(report.slow_response_check){assert.equal(report.slow_response_check(),1,'Automatic refresh must wait for a slow response');delete report.slow_response_check;report.slow_response_not_cancelled=true;}
    if(process.env.METERLINK_TEST_OUTAGE==='1'){
      assert.ok((await page.locator('#outage-duration').innerText()).includes('64 小时 55 分钟'));
      assert.ok((await page.locator('#outage-confirmation').innerText()).includes('主动断电'));
      report.user_confirmed_outage_visible=true;
    }
    assert.equal(await page.locator('#health').innerText(), '正常接收');
    assert.equal(await page.locator('#current-missing').innerText(), '0');
    report.initial_count = await page.locator('#current-count').innerText();
    await page.waitForTimeout(6500);
    report.refreshed_count = await page.locator('#current-count').innerText();
    assert.notEqual(report.initial_count,report.refreshed_count,'Live count must advance');
    await page.screenshot({path:path.join(output,'desktop.png'),fullPage:true});
    assert.ok(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth+1),'Desktop must fit');
    await page.getByRole('button',{name:'暂停刷新',exact:true}).click();
    const paused = await page.locator('#current-count').innerText();
    await page.waitForTimeout(5500);
    assert.equal(await page.locator('#current-count').innerText(), paused);
    await page.getByRole('button',{name:'继续刷新',exact:true}).click();
    await page.waitForTimeout(1500);
    await page.getByRole('button',{name:'5 分钟',exact:true}).click();
    await page.waitForTimeout(1000);
    const downloadWait=page.waitForEvent('download');
    await page.getByRole('button',{name:'导出图表数据',exact:true}).click();
    const download=await downloadWait;
    await download.saveAs(path.join(output,'chart.csv'));
    assert.ok(fs.readFileSync(path.join(output,'chart.csv'),'utf8').includes('value0_mean'));
    report.csv_export = true;
    await Promise.all([page.waitForResponse(r=>r.url().includes('event_filter=gap')&&r.status()===200),page.locator('#event-filter').selectOption('gap')]);
    assert.ok(await page.locator('#events').innerText());
    if(process.env.METERLINK_TEST_OUTAGE==='1')assert.ok((await page.locator('#events').innerText()).includes('接收出现空窗'));
    report.pause_resume_and_event_filter = true;
    const mobile = await browser.newContext({viewport:{width:390,height:844},isMobile:true,hasTouch:true});
    const phone = await mobile.newPage();observe(phone);
    await phone.goto(base,{waitUntil:'networkidle',timeout:25000});
    assert.equal(await phone.locator('#access-dialog').evaluate(x=>x.open),true);
    await phone.locator('#access-key').fill(token);
    await phone.getByRole('button',{name:'查看实时数据',exact:true}).click();
    await loaded(phone);
    assert.ok(await phone.evaluate(()=>document.documentElement.scrollWidth<=innerWidth+1),'Mobile must fit');
    await phone.screenshot({path:path.join(output,'mobile.png'),fullPage:true});
    await phone.locator('[data-device="ml-84c7bb54b108"]').click();
    await phone.waitForFunction(()=>document.querySelector('#device-name').textContent==='红外电表采集板');
    assert.equal(await phone.locator('#health').innerText(),'未收到新数据');
    assert.ok((await phone.locator('#chart0').innerText()).includes('暂无'));
    await phone.getByRole('button',{name:'查看末次采样窗口',exact:true}).click();
    await phone.waitForFunction(()=>document.querySelector('#chart-description').textContent.startsWith('历史窗口'));
    assert.equal(await phone.locator('#chart0 svg').count(),1);
    assert.ok((await phone.locator('#notice').innerText()).includes('未收到'));
    await phone.screenshot({path:path.join(output,'mobile-history.png'),fullPage:true});
    report.authenticated_mobile_and_history = true;
    report.mobile_no_horizontal_overflow = true;
    report.browser_errors = errors;
    assert.deepEqual(errors,[]);
    fs.writeFileSync(path.join(output,'browser-check.json'),JSON.stringify(report,null,2)+'\n');
    console.log(JSON.stringify(report));
  } finally {await browser.close();}
})().catch(e=>{console.error(scrub(e.stack));process.exitCode=1;});

const fs=require('fs');
const {chromium}=require(process.env.PLAYWRIGHT_MODULE);
(async()=>{
 const out=process.env.METERLINK_QA_OUTPUT, token=fs.readFileSync(process.env.METERLINK_VIEW_KEY,'utf8').trim();
 const browser=await chromium.launch({executablePath:process.env.CHROMIUM_PATH,headless:true,args:['--no-sandbox','--disable-dev-shm-usage']});
 const page=await browser.newPage({viewport:{width:1440,height:1000}});const errors=[];page.on('pageerror',e=>errors.push(e.message));
 await page.goto('http://8.138.246.166/meterlink/#token='+encodeURIComponent(token),{waitUntil:'domcontentloaded',timeout:30000});
 await page.waitForFunction(()=>document.getElementById('storage-used').textContent.includes('104,832'),{timeout:45000});
 const desktop=await page.evaluate(()=>({label:document.getElementById('device-name').textContent,storage:document.getElementById('storage-used').textContent,state:document.getElementById('storage-state').textContent,note:document.getElementById('storage-note').textContent,health:document.getElementById('health').textContent,rate:document.getElementById('sampling-rate').textContent,fragmentRemoved:!location.hash}));
 await page.screenshot({path:out+'/dashboard-desktop.png',fullPage:true});await page.setViewportSize({width:390,height:844});await page.screenshot({path:out+'/dashboard-mobile.png',fullPage:true});
 const mobile=await page.evaluate(()=>({width:innerWidth,scrollWidth:document.documentElement.scrollWidth}));
 fs.writeFileSync(out+'/browser-proof.json',JSON.stringify({desktop,mobile,errors,passed:errors.length===0&&mobile.scrollWidth<=mobile.width},null,2));
 console.log(JSON.stringify({desktop,mobile,errors}));await browser.close();
 if(errors.length||mobile.scrollWidth>mobile.width)process.exitCode=1;
})().catch(e=>{console.error(e.message);process.exitCode=1});

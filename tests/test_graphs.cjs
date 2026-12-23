// Run with Node, playwright-core and Chrome installed. No network or board needed.
const {chromium}=require('playwright-core');
const assert=require('node:assert/strict');
const path=require('node:path');
(async()=>{
 const browser=await chromium.launch({channel:'chrome',headless:true});
 try {
  const page=await browser.newPage({timezoneId:'Europe/Amsterdam',viewport:{width:1200,height:850}});
  const errors=[];
  await page.addInitScript(()=>{
    window.fullscreenCalls=0;
    Element.prototype.requestFullscreen=async()=>{window.fullscreenCalls++};
    document.exitFullscreen=async()=>{window.fullscreenCalls++};
  });
  page.on('pageerror',err=>{errors.push(err.message);console.error(err.message)});
  let empty=false, live=true, historyReads=0;
  await page.route('**/*',async route=>{
   const url=new URL(route.request().url());
   if(url.pathname==='/api/live'){
    const buf=Buffer.alloc(live?40:0);
    if(live)[13250,12900,15200,0x8000|(190<<6)|15,10900,9800,13500,1600,1950,44,
      500,2000,165,6920,46,0x8000+400].forEach((v,j)=>buf.writeUInt16LE(v,4+j*2));
    await route.fulfill({body:buf,contentType:'application/octet-stream'});
   }else if(url.pathname==='/api/history'){
    ++historyReads;
    const a=+url.searchParams.get('start'),b=+url.searchParams.get('end');
    assert.ok(b>a && b-a<=32*1440);
    const buf=Buffer.alloc(empty?0:(b-a)*40);
    for(let i=0;i<buf.length/40;i++){
     buf.writeUInt32LE(a+i,i*40);
     const wave=Math.sin(i/50);
     const values=[13400+wave*300,12900+wave*160,14600,i===0?14000:52,10700,9800,13500,1600,1950,44,
       1250+wave*330,4250+wave*420,165,0,Number(i%200<20),i===0?0x8000+340:i===1?0x9000+240:i===2?0xa000+124:0];
     if(i===1)values[5]=13500;
     if(i>=4){
       values[3]=0x8000 | (205<<6) | 12;
       values[9]=(65<<8) | 44;
       values[12]=((i===6?1:0)<<12) | 0xc00 | 165;
       values[13]=6925;
       values[14]=((i===5?1:0)<<14) | (88<<7) | 46;
       if([4,5,6,64].includes(i)){
         values[10]=i===5?300:100;
         values[11]=i===5?600:i===6?500:400;
         values[15]=0x8000+100*values[11]/values[10];
       }
       if(i===8)values[5]=0x8000 | (23<<10) | 413;
       if(i===10)values[5]=0x8000 | (31<<10) | 415;
       if(i===11)values[5]=65535;
       if(i===7){
         values[3]=0xffcc;
         values[9]=values[12]=values[13]=values[14]=65535;
       }
     }
     values.forEach((v,j)=>buf.writeUInt16LE(Math.round(v),i*40+4+j*2));
    }
    await route.fulfill({body:buf,headers:{'X-History-Start':String(Math.floor(Date.now()/60000)-100*1440)},contentType:'application/octet-stream'});
   }else if(url.pathname==='/api/status')await route.fulfill({json:{ready:true,version:'test',slot:'ota_0',firmware:'heisha_panel_p4.bin',capacity:8388608}});
   else if(['/','/update'].includes(url.pathname)) await route.fulfill({path:path.resolve(__dirname,'../main',url.pathname==='/'?'graphs.html':'ota.html')});
   else await route.abort();
  });
  const ready=()=>page.waitForFunction(()=>!request && rows.size>0);
  await page.goto('http://panel.test/');
  await ready();
  await page.waitForSelector('#liveStatus.online');
  const current=page.locator('#metrics b');
  assert.deepEqual(await current.allTextContents(),['19.2','52.0','32.5','44','500','4.00']);
  assert.match(await page.locator('#metrics').textContent(),/Target 19.0 °C/);
  assert.equal(await page.locator('article').count(),14);
  assert.deepEqual(await page.evaluate(()=>[rows.get(start)[3],rows.get(start+1)[3]]),[null,52]);
  assert.equal(await page.locator('article h2').first().textContent(),'COP');
  assert.deepEqual(await page.evaluate(()=>[0,1,2,3].map(i=>rows.get(start+i).slice(15,17))),
    [[0,3.4],[1,2.4],[null,1.24],[0,null]]);
  assert.deepEqual(await page.evaluate(()=>rows.get(start+4).slice(12,25)),
    [1.65,0,0,0,4,19.25,20.5,46,88,-63,1,1,0]);
  assert.deepEqual(await page.evaluate(()=>[9,12,13,14,17,18,19,20,21,24].map(i=>rows.get(start+7)[i])),
    Array(10).fill(null));
  assert.equal(await page.evaluate(()=>rows.get(start)[25]),5);
  assert.deepEqual(await page.evaluate(()=>[0,1,2].map(i=>rows.get(start+i).slice(27,29))),
    [[-2,null],[null,35],[null,null]]);
  assert.deepEqual(await page.locator('article').nth(5).locator('.legend button:visible').allTextContents(),
    ['Curve shift · K','Request · °C']);
  assert.deepEqual(await page.evaluate(()=>[8,9,10,11].map(i=>rows.get(start+i).slice(27,30))),
    [[null,23,21.3],[-2,null,null],[null,null,21.5],[null,null,null]]);
  assert.equal(await page.evaluate(()=>graphValue(start+9,29)),null);
  const roomLines=page.locator('article').nth(1).locator('.legend button:visible');
  assert.deepEqual(await roomLines.allTextContents(),['Room · °C','Target · °C','Internal thermostat · °C']);
  await page.evaluate(()=>{zoom=[start,start+8];render()});
  assert.deepEqual(await roomLines.allTextContents(),['Room · °C','Target · °C']);
  await page.evaluate(()=>{zoom=null;render()});
  assert.equal(await page.evaluate(()=>rows.get(start+64)[26]),3);
  assert.deepEqual(await page.evaluate(()=>{
    zoom=[start+4,start+6];render();
    const result=[...document.querySelectorAll('.averages strong')].map(e=>e.textContent);
    zoom=null;render();return result;
  }),['2.50','4.00','2.00']);
  assert.equal(await page.locator('.averages strong').nth(1).textContent(),'4.00');
  assert.match(await page.locator('.averages').textContent(),/Cooling5.00/);
  assert.deepEqual(await page.evaluate(()=>[rows.size,rows.get(start)[5],rows.get(start)[8]]),[1440,-2,1950]);
  assert.deepEqual(await page.evaluate(()=>['2026-03-29','2026-10-25'].map(day=>{
    const [a,b]=bounds('today',0,Date.parse(day+'T12:00Z')/60000);return (b-a)/60;
  })),[23,25]);
  // Simulate an interrupted minute during a restart without altering stored readings.
  const {tip,...gaps}=await page.evaluate(()=>{
    const saved=rows;
    rows=new Map(saved);
    const t=start+5;
    const previousRolling=rows.get(t-1)[26];
    rows.delete(t);
    zoom=[t,t+2];render();hover(t);
    const result={
      tip:document.querySelector('.tip').textContent,
      average:document.querySelector('.averages strong').textContent,
      instant:graphValue(t,16),rolling:graphValue(t,26)===previousRolling,stored:rows.has(t),
      zero:graphValue(t,14),singleField:graphValue(start+7,17),
      first:graphValue(start-1,0),last:graphValue(end,0),
      invalidCop:graphValue(start+3,16),differentUnit:graphValue(start+1,27)
    };
    rows.delete(t+1);
    result.long=[graphValue(t,0),graphValue(t+1,0)];
    hover(null);rows=saved;zoom=null;render();
    return result;
  });
  assert.match(tip,/Instant +4.00/);
  assert.deepEqual(gaps,{average:'5.00',instant:4,rolling:true,stored:false,
    zero:0,singleField:19.25,first:null,last:null,invalidCop:null,differentUnit:null,long:[null,null]});
  if(process.env.GRAPH_SCREENSHOT)await page.screenshot({path:process.env.GRAPH_SCREENSHOT});
  await page.click('#back');await ready();
  assert.equal(await page.isDisabled('#forward'),false);
  assert.equal(await current.first().textContent(),'19.2');
  live=false;
  await page.evaluate(()=>loadLive());
  assert.equal(await current.first().textContent(),'—');
  live=true;
  await page.evaluate(()=>loadLive());
  assert.equal(await current.first().textContent(),'19.2');
  await page.click('#forward');await ready();
  assert.equal(await page.isDisabled('#forward'),true);
  for(const key of await page.locator('option').evaluateAll(list=>list.map(o=>o.value))){
    await page.selectOption('#period',key);await ready();
  }
  await page.click('#forward');await ready();
  assert.equal(await page.inputValue('#period'),'this-month');
  await page.reload();await ready();
  assert.equal(await page.inputValue('#period'),'this-month');
  await page.selectOption('#period','3h');await ready();
  await page.reload();await ready();
  assert.equal(await page.inputValue('#period'),'3h');
  assert.equal(await page.evaluate(()=>end-start),180);
  const water=page.locator('article').nth(2);
  const flow=water.locator('.legend button').first();
  const brightLines=()=>water.locator('canvas').evaluate(canvas=>{
    const data=canvas.getContext('2d').getImageData(0,0,canvas.width,canvas.height).data;
    return colors.slice(0,3).map(color=>{
      const rgb=parseInt(color.slice(1),16);
      for(let i=0;i<data.length;i+=4){
        if(data[i+3]===255 && ((data[i]<<16)|(data[i+1]<<8)|data[i+2])===rgb)return true;
      }
      return false;
    });
  });
  const cop=page.locator('article').first().locator('.legend button');
  const instant=cop.first();
  await instant.click();
  await flow.click();
  await page.reload();await ready();
  assert.equal(await instant.getAttribute('aria-pressed'),'false');
  assert.equal(await cop.nth(1).getAttribute('aria-pressed'),'true');
  assert.deepEqual(await brightLines(),[false,true,true]);
  await instant.click();
  await flow.click();
  await page.reload();await ready();
  await water.locator('h2').hover();
  assert.equal(await instant.getAttribute('aria-pressed'),'true');
  assert.deepEqual(await brightLines(),[true,true,true]);
  await flow.hover();
  assert.deepEqual(await brightLines(),[true,false,false]);
  await flow.click();
  assert.deepEqual(await brightLines(),[false,true,true]);
  await flow.click();
  assert.deepEqual(await brightLines(),[true,false,false]);
  await water.locator('h2').hover();
  assert.deepEqual(await brightLines(),[true,true,true]);
  const box=await page.locator('canvas').first().boundingBox();
  await page.mouse.move(box.x+45+(box.width-54)*0.501,box.y+55);
  const tips=page.locator('.tip:visible');
  assert.equal(await tips.count(),14);
  const labels=await tips.allTextContents();
  assert.ok(labels.every(text=>text.split('\n')[0]===labels[0].split('\n')[0]));
  assert.match(labels[0],/Instant +—/);
  assert.match(labels[1],/Room +19.25 °C\nTarget +20.5 °C/);
  assert.match(labels[13],/Battery +88 %\nSignal +-63 dBm/);
  assert.match(labels[3],/Tank +46 °C\nPanel target +52 °C/);
  assert.match(labels[6],/Water flow +16 L\/min\nSpeed +1950 rpm/);
  assert.equal(await page.locator('.guide:visible').count(),14);
  await page.locator('.guide').evaluateAll(guides=>guides.forEach((g,i)=>{
    const rightMargin=[5,6,7,13].includes(i)?45:9;
    const midpoint=(g.parentNode.clientWidth+45-rightMargin)/2;
    if(Math.abs(parseFloat(g.style.left)-midpoint)>1||getComputedStyle(g).borderLeftStyle!=='dashed')
      throw Error('Misaligned or missing guide on graph '+i);
  }));
  await page.mouse.move(box.x,box.y-10);
  assert.equal(await page.locator('.tip:visible,.guide:visible').count(),0);
  await page.mouse.move(box.x+80,box.y+55);await page.mouse.down();
  await page.mouse.move(box.x+260,box.y+55);await page.mouse.up();
  assert.ok(await page.isVisible('#reset'));
  const width=await page.evaluate(()=>zoom[1]-zoom[0]);
  const beforeRefresh=historyReads;
  await page.evaluate(()=>load(true));
  assert.equal(historyReads,beforeRefresh);
  assert.equal(await page.evaluate(()=>rows.size),180);
  await page.click('#back');await ready();
  assert.equal(await page.evaluate(()=>end-start),width);
  await page.click('#forward');await ready();
  await page.click('#reset');await ready();
  assert.equal(await page.evaluate(()=>end-start),180);
  await page.locator('.expand').first().click();
  assert.equal(await page.locator('article:visible').count(),1);
  await page.keyboard.press('Escape');
  await page.click('#all');
  assert.ok(await page.locator('body.wide').count());
  await page.keyboard.press('Escape');
  assert.equal(await page.evaluate(()=>window.fullscreenCalls),0);
  await page.setViewportSize({width:360,height:740});
  assert.equal(await page.evaluate(()=>document.documentElement.scrollWidth),360);
  const mobile=await browser.newPage({hasTouch:true,viewport:{width:360,height:740}});
  await mobile.route('**/*',async route=>{
    const url=new URL(route.request().url());
    if(url.pathname==='/')await route.fulfill({path:path.resolve(__dirname,'../main/graphs.html')});
    else await route.fulfill({body:Buffer.alloc(0)});
  });
  await mobile.goto('http://panel.test/');
  await mobile.locator('canvas').first().tap();
  assert.equal(await mobile.locator('.guide:visible').count(),14);
  await mobile.locator('h1').tap();
  assert.equal(await mobile.locator('.guide:visible').count(),0);
  await mobile.close();
  empty=true;
  await page.selectOption('#period','7d');
  await page.waitForFunction(()=>!request && rows.size===0);
  assert.equal(await page.locator('.averages strong').textContent(),'—');
  await page.click('a[href="/update"]');
  await page.waitForFunction(()=>document.querySelector('#status').textContent==='Ready to update.');
  empty=false;
  await page.click('a[href="/"]');await ready();
  assert.equal(await page.inputValue('#period'),'7d');
  await page.evaluate(()=>localStorage.setItem(periodKey,'invalid'));
  await page.reload();await ready();
  assert.equal(await page.inputValue('#period'),'24h');
  await page.addInitScript(()=>Object.defineProperty(window,'localStorage',{get(){throw new Error('Blocked')}}));
  await page.reload();await ready();
  await page.selectOption('#period','3h');await ready();
  assert.equal(await page.evaluate(()=>end-start),180);
  await instant.click();
  assert.equal(await instant.getAttribute('aria-pressed'),'false');
  assert.deepEqual(errors,[]);
  console.log('Graph decoding, weighted COP, hover, periods, DST, zoom, layout, empty history and update link passed.');
 }finally{await browser.close()}
})().catch(err=>{console.error(err);process.exitCode=1});

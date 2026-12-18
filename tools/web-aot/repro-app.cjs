// Diagnose a generated app without modifying its files. Instrument only the
// test browser's side-module imports/entrypoints; capture bounded PC/helper
// traces so an out-of-bounds exception can be mapped back to the AOT ABI.
'use strict';
const fs = require('node:fs/promises');
const http = require('node:http');
const path = require('node:path');
const {chromium} = require('../../web/llvm-jit/node_modules/playwright-core');
(async () => {
  const root = path.resolve(process.argv[2]);
  const reportPath = path.resolve(process.argv[3] || '.xyo-web-aot/repro-app.json');
  const seconds = Number(process.env.XYO_REPRO_SECONDS || 20);
  const diagnostics = process.env.XYO_REPRO_TRACE !== '0';
  const server = http.createServer(async (req, res) => {
    const name = new URL(req.url, 'http://localhost').pathname;
    const file = path.resolve(root, '.' + (name === '/' ? '/index.html' : name));
    if (!file.startsWith(root + path.sep)) {res.writeHead(403).end();return;}
    try {
      const bytes = await fs.readFile(file);
      res.writeHead(200, {'Content-Type': ({'.js':'text/javascript','.json':'application/json','.html':'text/html','.wasm':'application/wasm'})[path.extname(file)] || 'application/octet-stream'}).end(bytes);
    } catch {res.writeHead(404).end();}
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  let browser;
  const report = {root, diagnostics, console: [], errors: []};
  try {
    browser = await chromium.launch({executablePath: process.env.CHROME_PATH || '/usr/bin/google-chrome-stable',headless:true,args:['--no-sandbox','--disable-dev-shm-usage']});
    const page = await browser.newPage({viewport:{width:1280,height:1000}});
    page.setDefaultTimeout(120000);
    page.on('console', msg => {report.console.push(msg.type()+': '+msg.text()); if(report.console.length>2000)report.console.shift();});
    page.on('pageerror', error => report.errors.push(String(error.stack || error)));
    const testEnv = {};
    for(const name of ['XYO_GC_POOL','XYO_GC_DEBUG'])
      if(process.env['XYO_REPRO_'+name])testEnv[name]=process.env['XYO_REPRO_'+name];
    report.testEnv=testEnv;
    if(Object.keys(testEnv).length)await page.route('**/player.js',async route=>{
      const response=await route.fetch();
      const source=await response.text();
      const entries=Object.entries(testEnv).map(([key,value])=>key+':'+JSON.stringify(value)).join(',');
      await route.fulfill({response,body:source.replace("XYO_AUDIO_SYNC: '1'", "XYO_AUDIO_SYNC: '1',"+entries)});
    });
    if (diagnostics) await page.addInitScript(() => {
      const NativeInstance = WebAssembly.Instance;
      let sequence = 0, nextInstance = 0;
      const trace = window.xyoReproTrace = new Array(64);
      const polls = window.xyoReproPolls = Object.create(null);
      const describe = (memory, ctx) => {
        const result = {ctx:ctx>>>0, bytes:memory.buffer.byteLength};
        try {result.pc=String(new DataView(memory.buffer).getBigUint64(ctx>>>0,true));} catch {result.pc='OUT_OF_BOUNDS';}
        return result;
      };
      WebAssembly.Instance = new Proxy(NativeInstance, {construct(target,args) {
        const [module, imports] = args;
        if (!imports || !imports.env || typeof imports.env.g !== 'function')return Reflect.construct(target,args,target);
        const memory=imports.env.memory, id=nextInstance++, original=imports.env.g;
        imports.env.g = function(ctx,mbox) {
          const dv=new DataView(memory.buffer);
          const helper=dv.getInt32(mbox,true),binding=dv.getInt32(mbox+4,true);
          const args=[dv.getBigUint64(mbox+8,true),dv.getBigUint64(mbox+16,true),dv.getBigUint64(mbox+24,true)];
          const event={sequence:sequence++,instance:id,...describe(memory,ctx),helper,binding,args:args.map(x=>String(x))};
          trace[event.sequence%trace.length]=event;
          polls[id+':'+helper]=event;
          try{
            const result=original(ctx,mbox);
            if(helper===79||helper===78)event.result=String(dv.getBigUint64(mbox,true));
            return result;
          }catch(error){
            event.error=String(error.stack||error);
            window.xyoReproTrap=event;
            console.error('AOT_HELPER_TRAP '+JSON.stringify(event));
            throw error;
          }
        };
        const instance=Reflect.construct(target,args,target);
        const exports={...instance.exports};
        if(typeof exports.f==='function') {
          const f=exports.f;
          exports.f=function(ctx){
            try{return f(ctx);}catch(error){
              const event={instance:id,...describe(memory,ctx),error:String(error.stack||error),recent:trace.filter(Boolean).sort((a,b)=>a.sequence-b.sequence)};
              window.xyoReproTrap=event;
              console.error('AOT_ENTRY_TRAP '+JSON.stringify(event));
              throw error;
            }
          };
        }
        return new Proxy(instance,{get(t,key){return key==='exports'?exports:Reflect.get(t,key,t);}});
      }});
    });
    await page.goto('http://127.0.0.1:'+server.address().port+'/');
    await page.waitForFunction(()=>!document.getElementById('start').disabled || document.getElementById('status').textContent.startsWith('起動失敗'),null,{timeout:120000});
    report.ready=await page.locator('#status').textContent();
    if(await page.locator('#start').isEnabled()) {
      await page.locator('#start').click({timeout:120000});
      if (process.env.XYO_REPRO_INPUT || process.env.XYO_REPRO_ACTIONS) {
        if(process.env.XYO_REPRO_WAIT_HELPER)
          await page.waitForFunction(key=>Boolean(window.xyoReproPolls?.[key]),process.env.XYO_REPRO_WAIT_HELPER,{timeout:120000});
        await page.locator('#canvas').focus();
        const actions=process.env.XYO_REPRO_ACTIONS?JSON.parse(process.env.XYO_REPRO_ACTIONS):process.env.XYO_REPRO_INPUT.split(',').map(key=>({key}));
        report.actions=[];
        for (let i=0;i<actions.length;++i) {
          const action=actions[i];
          // This delay is part of the recorded game input sequence, not a
          // polling loop waiting for a tool/background task to finish.
          if(action.waitMs)await page.waitForTimeout(action.waitMs);
          if(await page.evaluate(()=>Boolean(window.xyoReproTrap)))break;
          if(action.key)await page.keyboard.press(action.key,{delay:Number(action.holdMs||process.env.XYO_REPRO_KEY_DELAY||1000)});
          if(action.mouse)await page.mouse.click(action.mouse[0],action.mouse[1],{delay:300});
          report.actions.push(action);
          await page.screenshot({path:reportPath+'.step'+i+'.png'});
        }
      }
      await page.waitForFunction(()=>window.xyoReproTrap || document.getElementById('status').textContent.startsWith('起動失敗'),null,{timeout:seconds*1000}).catch(error=>{report.observation=String(error);});
      report.trap=await page.evaluate(()=>window.xyoReproTrap || null).catch(()=>null);

      report.trace=await page.evaluate(()=>(window.xyoReproTrace || []).filter(Boolean).sort((a,b)=>a.sequence-b.sequence)).catch(()=>null);
      report.memory=await page.evaluate(()=>window.xyoAot?.module?.wasmMemory?.buffer?.byteLength).catch(()=>null);
    }
    report.status=await page.locator('#status').textContent();
    await page.screenshot({path:reportPath+'.png'});
  } catch(error) {report.harnessError=String(error.stack||error);}
  finally {
    if(browser)await browser.close();
    await new Promise(resolve=>server.close(resolve));
    await fs.writeFile(reportPath,JSON.stringify(report,null,2)+'\n');
  }
  console.log(JSON.stringify({report:reportPath,trap:report.trap,status:report.status,errors:report.errors},null,2));
  if(report.harnessError)process.exitCode=1;
})().catch(error=>{console.error(error);process.exitCode=1;});

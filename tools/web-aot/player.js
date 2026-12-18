'use strict';
(async () => {
  const status = document.getElementById('status');
  const start = document.getElementById('start');
  const canvas = document.getElementById('canvas');
  const fail = error => { status.textContent = '起動失敗: ' + error.message; console.error(error); };
  async function fetchBytes(name, hash) {
    const response = await fetch(name, {cache: 'no-cache'});
    if (!response.ok) throw new Error(name + ': HTTP ' + response.status);
    const bytes = await response.arrayBuffer();
    // build.py prepends sha256.js, which retains integrity verification on
    // HTTP origins where Web Crypto's secure-context API is unavailable.
    const digest = await globalThis.xyoSha256(bytes);
    if (digest !== hash) throw new Error(name + ': ビルドの整合性が一致しません');
    return new Uint8Array(bytes);
  }
  try {
    const response = await fetch('build.json', {cache: 'no-cache'});
    if (!response.ok) throw new Error('build.json: HTTP ' + response.status);
    const report = await response.json();
    if (report.version !== 1 || report.mode !== 'full-aot' || report.compiledScripts !== report.totalScripts || report.fallbackScripts !== 0)
      throw new Error('完全 AOT ではないビルドは起動できません');
    const names = ['browser.js', 'browser.wasm', 'project.sb3', 'aot.json',
      ...(report.files['svg.json'] ? ['svg.json'] : [])];
    const assets = Object.fromEntries(await Promise.all(names.map(async name =>
      [name, await fetchBytes(name, report.files[name])])));
    // Verify JS before executing it. These hashes bind the build together;
    // they are not authentication against a compromised hosting origin.
    const source = URL.createObjectURL(new Blob([assets['browser.js']], {type: 'text/javascript'}));
    try {
      await new Promise((resolve, reject) => {
        const script = document.createElement('script');
        script.src = source; script.onload = resolve; script.onerror = reject;
        document.head.append(script);
      });
    } finally { URL.revokeObjectURL(source); }
    const memory = new WebAssembly.Memory({initial: 256, maximum: 32768});
    const module = await createXyo({
      wasmMemory: memory,
      // instantiateWasm is an explicit incoming API even on Emscripten 6,
      // whose default INCOMING_MODULE_JS_API excludes wasmBinary.
      instantiateWasm(imports, receive) {
        const instance = new WebAssembly.Instance(new WebAssembly.Module(assets['browser.wasm']), imports);
        receive(instance);
        return instance.exports;
      },
      noInitialRun: true, canvas,
      print: text => { console.log(text); },
      printErr: text => { console.error(text); },
      preRun: [function (m) {
        Object.assign(m.ENV, {
          XYO_WEB_AOT: '/aot.json', XYO_JIT_MODE: 'eager', XYO_JIT_MEGA: '0',
          XYO_NESTED_WASM: '0', XYO_PAR: '0', XYO_AUDIO_SYNC: '1', XYO_SKIN_CACHE: '0',
        });
        m.FS.writeFile('/project.sb3', assets['project.sb3']);
        m.FS.writeFile('/aot.json', assets['aot.json']);
      }],
    });
    if (assets['svg.json']) {
      status.textContent = 'SVG コスチュームを準備中…';
      const svgManifest = JSON.parse(new TextDecoder().decode(assets['svg.json']));
      await globalThis.xyoPrepareSvgAssets(module, svgManifest);
    }
    window.xyoAot = {module, report};
    status.textContent = 'AOT 対象 ' + report.compiledScripts + ' / ' + report.totalScripts +
      ' スクリプト（完全 AOT・インタプリタへの復帰なし）。起動すると再生を開始します。';
    start.disabled = false;
    start.addEventListener('click', () => {
      start.disabled = true;
      status.textContent = '実行中 — 完全 WebAssembly AOT';
      canvas.focus();
      try { module.callMain(['play', '/project.sb3', '--jit=eager', '--no-mega']); }
      catch (error) { if (error.name !== 'ExitStatus') fail(error); }
    }, {once: true});
  } catch (error) { fail(error); }
})();

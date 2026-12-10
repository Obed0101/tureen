// Document-start invoke adapter. Only the dev runtime embeds this file.
// Native startup calls wait until the host selects live or replay mode.
(nativeInvoke, observe, runtime) => {
  "use strict";
  let release;
  const configured = new Promise(r => { release = r; });
  let mode, tape, consumed = 0, pending = 0, divergence = "", recordingError = "";
  const ipc = [], steps = [], inputs = [], tests = [], mocks = new Map(), completions = new Map();
  let completed = 0;
  const privateSelector = '[data-tureen-redact],input[type=password],input[autocomplete*=password]';
  const privateText = /authorization|set-cookie|\bcookie\s*[:=]|bearer\s+|password|api[_-]?key|secret|token|(?:gh[pousr]_|github_pat_|sk-|AKIA|xox[baprs]-|AIza)[a-zA-Z0-9_-]{8,}|eyJ[\w-]+\.[\w-]+\./i;
  const safe = s => privateText.test(String(s)) ? '[redacted]' : String(s).slice(0, 240);
  function privateValues() {
    const values = new Set();
    for (const el of document.querySelectorAll(privateSelector)) {
      for (const v of [el.value, el.textContent]) if (typeof v === 'string' && v.trim()) values.add(v);
      if (values.size > 256) return null;  // redact the whole message, never truncate the deny list
    }
    return values;
  }
  function sensitive(text, values = privateValues()) {
    if (privateText.test(text) || !values) return true;
    for (const value of values) if (text.includes(value)) return true;
    return false;
  }
  const redactMessage = s => sensitive(s) ? '[redacted]' : s;
  const clone = x => x === undefined ? null : JSON.parse(JSON.stringify(x));
  const stable = x => JSON.stringify(x, (_, v) => !v || typeof v !== 'object' || Array.isArray(v) ? v :
    Object.fromEntries(Object.keys(v).sort().map(k => [k, v[k]])));
  const role = e => window.__tureen_dev.roleOf(e);
  const label = e => (e.getAttribute('aria-labelledby') || '').split(/\s+/)
    .map(id => document.getElementById(id)?.textContent || '').join(' ').trim() ||
    e.getAttribute('aria-label') || Array.from(e.labels || [], l => l.textContent.trim()).join(' ');
  const name = e => window.__tureen_dev.nameOf(e,role(e)) || (e.textContent || '').trim();
  const visible = e => !e.closest('[hidden],[aria-hidden=true]') && e.getClientRects().length &&
    getComputedStyle(e).visibility !== 'hidden';
  function snapshot(recording = false) {
    const nodes = [], positions = new Map(), protect = privateValues();
    const display = s => sensitive(s, protect) ? '[redacted]' : safe(s);
    for (const e of document.body?.querySelectorAll('*') || []) {
      if (e.closest(privateSelector + ',script,style,template') || !visible(e)) continue;
      if (nodes.length >= 400) {
        if (recording) throw Error('DOM exceeds recording limit');
        break;
      }
      let parent = e.parentElement;
      while (parent && !positions.has(parent)) parent = parent.parentElement;
      const entry = {tag:e.localName,parent:parent ? positions.get(parent) : null};
      positions.set(e,nodes.length);
      if (e.id) entry.id = display(e.id);
      if (role(e)) entry.role = role(e);
      // An ancestor's textContent may include a redacted descendant.
      if (!e.querySelector(privateSelector) && !e.hasAttribute('aria-labelledby') &&
          !Array.from(e.labels || []).some(l => l.closest(privateSelector) || l.querySelector(privateSelector)))
        entry.text = display(name(e));
      if (e.type === 'checkbox' || e.type === 'radio') entry.checked = e.checked;
      if (recording && ('value' in e) && typeof e.value === 'string') entry.value = display(e.value);
      nodes.push(entry);
    }
    return nodes;
  }
  const beforeAfter = {before:[], after:[]};
  let failedLocator = null;
  function matches(l) {
    if (l.by === 'css') return Array.from(document.querySelectorAll(l.value)).filter(visible);
    return Array.from(document.body.querySelectorAll('*')).filter(e => visible(e) && (
      l.by === 'role' ? role(e) === l.value && (l.name === undefined || name(e) === l.name) :
      l.by === 'label' ? label(e) === l.value :
      l.by === 'testId' ? e.getAttribute('data-testid') === l.value :
      name(e) === l.value && !Array.from(e.children).some(c => name(c) === l.value)));
  }
  async function until(check, timeout = 2500) {
    if (!Number.isFinite(timeout) || timeout < 0 || timeout > 30000) throw Error('invalid timeoutMs');
    const end = performance.now() + timeout;
    do {
      if (divergence) throw Error(divergence);
      const v = check();
      if (v) return v;
      await new Promise(r => setTimeout(r, 20));
    } while (performance.now() < end);
    throw Error('condition did not match before timeout');
  }
  async function step(action, loc, fn) {
    if (steps.length >= 512) throw Error('step limit');
    const row = {action, locator:loc, gen:steps.length + 1, ok:false};
    steps.push(row);
    const start = performance.now();
    beforeAfter.before = snapshot();
    try {
      const r = await fn(); row.ok = true; return r;
    } catch (e) { failedLocator = loc; throw e; }
    finally { row.durationMs = Math.round(performance.now() - start); beforeAfter.after = snapshot(); }
  }
  async function action(kind, l, value, options = {}) {
    await step(kind, l, async () => {
      const el = await until(() => { const a = matches(l); return a.length === 1 && !a[0].disabled && a[0]; }, options.timeoutMs);
      if (kind === 'click') el.click();
      else {
        if (!(el instanceof HTMLInputElement || el instanceof HTMLTextAreaElement)) throw Error('fill needs a text field');
        el.value = value; el.dispatchEvent(new Event('input', {bubbles:true}));
        el.dispatchEvent(new Event('change', {bubbles:true}));
      }
    });
  }
  const locator = (by, value, options = {}) => {
    const l = {by, value, ...options};
    return {l, click:o => action('click', l, undefined, o), fill:(v,o) => action('fill', l, v, o)};
  };
  const win = {getByRole:(v,o) => locator('role',v,o), getByLabel:v => locator('label',v),
    getByTestId:v => locator('testId',v), getByText:v => locator('text',v), locator:v => locator('css',v)};
  function file(path, directory = 'data') {
    if (typeof path !== 'string' || path.includes('\\') || path.split('/').some(p => !p || p === '.' || p === '..') ||
        !['data','temp'].includes(directory)) throw Error('expected a relative sandbox file');
    return {path, read:async () => {
      const root = await invoke(directory === 'data' ? 'path.appDataDir' : 'path.tempDir');
      return invoke('fs.readTextFile', {path:root+'/'+path});
    }};
  }
  const app = {window:async id => { if (id !== 'main') throw Error('only main is supported'); return win; },
    mock:(op, response) => mocks.set(op, response), call:(op,args) => invoke(op,args), file,
    events:{watch:name => {
      const stream = {name, emitted:false};
      window.__tureen.on(name, () => {stream.emitted = true;});
      return stream;
    }}, ipc:{}, permissions:{}};
  const expect = target => ({
    toHaveText:(expected, options = {}) => step('toHaveText', target.l, () => until(() => {
      const a = matches(target.l); return a.length === 1 && a[0].textContent.trim() === expected;
    }, options.timeoutMs).catch(() => { throw Error('expected text: '+safe(expected)); })),
    toHaveCalled:op => step('toHaveCalled', {operation:op}, () => until(() => ipc.some(x => x.op === op))),
    toHaveEmitted:() => step('toHaveEmitted', {event:target.name}, () => until(() => target.emitted)),
    toHaveContents:text => step('toHaveContents', {file:target.path}, async () => {
      if (await target.read() !== text) throw Error('sandbox file contents did not match');
    }),
    toHaveNoDenials:() => step('toHaveNoDenials', null, async () => {
      await until(() => pending === 0);
      if (ipc.some(x => x.error === 'E_PERMISSION_DENIED')) throw Error('permission denied; see permissions.ndjson');
    })
  });
  const test = (name, fn) => {
    if (typeof name !== 'string' || !name || tests.some(t => t.name === name) ||
        tests.length >= 128 || typeof fn !== 'function') throw Error('invalid or duplicate test');
    tests.push({name, fn});
  };
  let started = performance.now(), dropped = 0;
  function configure(m, t) {
    if (mode) throw Error('already configured');
    mode = m; tape = t; started = performance.now(); release();
  }
  const invoke = async (op, args = {}, opts = {}) => {
    if (!observe) await configured;
    if (ipc.length >= 512) {
      if (observe) { ipc.shift(); dropped++; }
      else { divergence = 'IPC limit'; throw Error(divergence); }
    }
    const entry = {op, atMs:Math.round(performance.now()-started)};
    ipc.push(entry); pending++;
    try {
      let result;
      if (mode === 'hermetic') {
        const rec = tape.ipc[consumed++];
        if (!rec || op !== rec.op || stable(args) !== stable(rec.args)) {
          divergence = 'unexpected IPC at call ' + consumed + ': ' + op; throw Error(divergence);
        }
        // Requests may overlap and finish out of invocation order. Release
        // each response only after its recorded predecessors have settled.
        await new Promise(resolve => {
          completions.set(rec.completion, resolve);
          if (rec.completion === completed) resolve();
        });
        if (rec.error) throw Object.assign(Error(rec.error), {code:rec.error});
        result = clone(rec.result);
      } else {
        if (mode === 'record') entry.args = clone(args);
        if (mocks.has(op)) {
          const mock = mocks.get(op);
          result = typeof mock === 'function' ? await mock(args) : clone(mock);
        } else result = await nativeInvoke(op,args,opts);
        if (mode === 'record') {
          if (opts.body !== undefined || opts.binary || result instanceof ArrayBuffer ||
              ArrayBuffer.isView(result)) recordingError = 'binary IPC is not recordable';
          else entry.result = clone(result);
        }
      }
      return result;
    } catch (e) { entry.error = e.code || 'E_CALL'; throw e; }
    finally {
      pending--; entry.durationMs = Math.round(performance.now()-started-entry.atMs);
      entry.completion = completed++;
      if (mode === 'hermetic') {
        completions.delete(entry.completion);
        completions.get(completed)?.();
      }
    }
  };
  // Capture actual input events, whether generated by the runner or a human.
  function capture(e) {
    if (mode !== 'record' && !observe) return;
    const el = e.target;
    if (!(el instanceof Element)) return;
    if (mode === 'record' && (e.type === 'drop' || e.type === 'wheel' ||
        (e.type === 'keydown' && (e.ctrlKey || e.metaKey || e.altKey || e.key === 'Enter')))) {
      recordingError = 'this session uses an unsupported input'; return;
    }
    if (!['click','input'].includes(e.type)) return;
    const value = e.type === 'input' ? el.value : undefined;
    if (el.closest(privateSelector) || (value && privateText.test(value))) {
      recordingError = 'private input cannot be recorded'; return;
    }
    if (e.type === 'input' && (el.type === 'checkbox' || el.type === 'radio')) return;
    if (e.type === 'input' && !(el instanceof HTMLInputElement || el instanceof HTMLTextAreaElement)) {
      recordingError = 'only text edits can be recorded'; return;
    }
    const l = el.id ? {by:'css',value:'#'+CSS.escape(el.id)} : {by:'role',value:role(el),name:name(el)};
    if (!l.value || matches(l).length !== 1 || inputs.length >= 512) {
      recordingError = 'input has no unique locator or exceeds recording limit'; return;
    }
    if (observe) {
      if (steps.length >= 512) steps.shift();
      steps.push({action:e.type, locator:l, atMs:Math.round(performance.now()-started)});
      return;
    }
    inputs.push({kind:e.type === 'click' ? 'click':'fill',locator:l,value,afterCalls:ipc.length,
      atMs:Math.round(performance.now()-started)});
  }
  for (const type of observe ? ['input','click'] : ['input','click','keydown','wheel','drop'])
    document.addEventListener(type, capture, true);
  function diagnostics() {
    const protect = privateValues();
    const scrub = (_,v) => typeof v === 'string' ? (sensitive(v,protect) ? '[redacted]' : safe(v)) : v;
    const loc = failedLocator && JSON.parse(JSON.stringify(failedLocator, scrub));
    const after = !observe && steps.length && !steps[steps.length-1].ok ? beforeAfter.after : snapshot();
    const needle = (loc?.name || loc?.value || '').toLowerCase();
    const score = n => (n.role === loc?.value ? 4 : 0) + (needle && n.text?.toLowerCase().includes(needle) ? 2 : 0);
    return {steps:steps.map(s => ({...s,locator:s.locator && JSON.parse(JSON.stringify(s.locator,scrub))})),
      ...beforeAfter, after, locator:loc,
      nearest:loc ? after.filter(n => n.role).sort((a,b) => score(b)-score(a)).slice(0,8) : [],
      ipc:ipc.map(({op,error,atMs,durationMs}) => ({op:safe(op),error,atMs,durationMs})),
      environment:{runtime, engine:navigator.userAgent, platform:navigator.platform, width:innerWidth, height:innerHeight, droppedIpc:dropped}};
  }
  const masked = new Map();
  let observer;
  function unmask() {
    observer?.disconnect(); observer = null;
    for (const [el, [value, priority]] of masked) el.style.setProperty('opacity', value, priority);
    masked.clear();
    return true;
  }
  function mask() {
    function hide(el) {
      if (el.matches(privateSelector+',input,textarea,iframe,canvas,video,img,object,embed') ||
          Array.from(el.childNodes).some(n => n.nodeType === 3 && privateText.test(n.textContent))) {
        if (!masked.has(el)) masked.set(el,[el.style.getPropertyValue('opacity'),el.style.getPropertyPriority('opacity')]);
        if (el.style.getPropertyValue('opacity') !== '0') el.style.setProperty('opacity','0','important');
      }
    }
    function tree(el) { if (el instanceof Element) {hide(el); el.querySelectorAll('*').forEach(hide);} }
    tree(document.documentElement);
    observer = new MutationObserver(records => {
      for (const m of records) {
        if (m.target instanceof Element) hide(m.target);
        else if (m.target.parentElement) hide(m.target.parentElement);
        m.addedNodes.forEach(tree);
      }
    });
    observer.observe(document.documentElement,{subtree:true,attributes:true,childList:true,characterData:true});
    // If an active animation or engine restriction prevents masking, no PNG.
    return new Promise(r => requestAnimationFrame(() => requestAnimationFrame(() =>
      r(Array.from(masked.keys()).every(el => !el.isConnected || getComputedStyle(el).opacity === '0')))));
  }
  async function recorded() {
    await until(() => pending === 0);
    const t = {version:1, inputs, ipc, final:snapshot(true)};
    if (recordingError || sensitive(JSON.stringify(t))) throw Error(recordingError || 'sensitive data in recording');
    return t;
  }
  async function replay() {
    for (const input of tape.inputs) {
      await until(() => ipc.length >= input.afterCalls);
      await action(input.kind,input.locator,input.value);
    }
    await until(() => !pending && ipc.length === tape.ipc.length && stable(snapshot(true)) === stable(tape.final));
    return {calls:ipc.length, inputs:tape.inputs.length, final:snapshot(true)};
  }
  Object.defineProperty(window,'__tureen_evidence',{value:Object.freeze({diagnostics,mask,unmask,redactMessage})});
  if (observe) return invoke;
  let outcome;
  function launch(fn) {
    if (outcome) throw Error('already running');
    outcome = {done:false};
    Promise.resolve().then(fn).then(value => {outcome = {done:true,value};},
      e => {outcome = {done:true,error:safe(redactMessage(String(e?.message || e)))};});
    return true;
  }
  Object.defineProperty(window,'__tureen_test',{value:Object.freeze({configure, test, expect, names:() => tests.map(t => t.name),
    run:async i => { await tests[i].fn({app}); await until(() => pending === 0); return true; },
    diagnostics, mask, recorded, replay, launch, status:() => outcome})});
  return invoke;
}

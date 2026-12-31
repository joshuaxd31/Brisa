// node tests/viewer.js [results/v2] [extendida] — Node 18.17+ and Python, no network or npm packages.
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const {tmpdir} = require('node:os');
const {execFileSync} = require('node:child_process');
const lab = path.resolve(__dirname, '..');
const source = path.resolve(process.argv[2] || path.join(lab, 'results', 'v2'));
const demo = process.argv[3] || (fs.existsSync(path.join(source, 'extendida', 'internal.csv')) ? 'extendida' : 'lectura');

// Exercise the actual inline script and event handlers, checking canvas coordinates.
function viewer(file) {
  const html = fs.readFileSync(file, 'utf8');
  const ids = Object.fromEntries([...html.matchAll(/ id="(\w+)"/g)].map(m => [m[1], element()]));
  function element() {
    return {style: {setProperty() {}}, append() {}, setAttribute(k,v) {this[k] = String(v);},
            getAttribute(k) {return this[k];}, textContent: ''};
  }
  const options = [];
  const point = (x,y) => assert(Number.isFinite(x) && Number.isFinite(y), `Invalid point ${x},${y}`);
  const ctx = {scale() {}, setLineDash() {}, stroke() {}, beginPath() {}, measureText: () => ({width: 40}),
               moveTo: point, lineTo: point, fillRect: point, fillText: (_,x,y) => point(x,y)};
  ids.chart.getContext = () => ctx;
  Object.assign(ids.plot, {clientWidth: 900, clientHeight: 400, setPointerCapture() {}, getBoundingClientRect: () => ({left: 0})});
  ids.runs.add = option => {
    ids.runs.length = options.push(option);
    if (options.length === 1) ids.runs.value = option.value;
  };
  const context = vm.createContext({document: {getElementById: id => ids[id], createElement: element},
    window: {}, devicePixelRatio: 1, ResizeObserver: class {observe() {}},
    Option: class {constructor(text,value) {Object.assign(this,{text,value});}}});
  vm.runInContext(html.match(/<script>([\s\S]*?)<\/script>/)[1], context, {filename: file});
  return {ids, options, context, rows: () => vm.runInContext('rows', context)};
}

async function check(dir) {
  const plain = viewer(path.join(lab, 'visor.html'));
  const report = viewer(path.join(dir, 'grafica.html'));
  const {ids,options} = report;
  assert.equal(ids.name.textContent, `${demo}/internal.csv`);
  const names = new Map(options.map(o => [o.value,o.text]));
  const summary = JSON.parse(fs.readFileSync(path.join(dir,'resumen.json'),'utf8'));
  const contexts = new Set([
    'Home · local', 'Test · local', 'Comparison · action=render', 'Comparison · WinHTTP',
    'Internet · embedded YouTube', 'Internet · address bar', 'Internet · address bar and YouTube',
    'Internet · address bar and YouTube · WinHTTP', 'Internet', 'Other'
  ]);
  for (const [key,info] of Object.entries(summary)) {
    assert(contexts.has(info.context), `${key}: unexpected context ${info.context}`);
    const prefix = (info.ok ? '' : 'Failed · ') + info.context + ' · ';
    assert(names.get(`${key}/internal.csv`).startsWith(prefix), key);
    if(info.url?.includes('action=render')) assert.equal(info.context, 'Comparison · action=render');
    if(info.url?.startsWith('http://127.0.0.1:')) assert.equal(info.context, 'Test · local');
  }
  const sources = {profile: 'External profile · CPU and processes', internal: 'Internal', bench: 'External · bench.py'};
  const counts = {internal: 0, bench: 0, profile: 0, excluded: 0};
  let samples = 0;
  for (const name of fs.readdirSync(dir, {recursive: true}).filter(n => n.endsWith('.csv'))) {
    const csv = fs.readFileSync(path.join(dir,name), 'utf8');
    const key = name.split(path.sep).join('/');
    if (key.startsWith('anteriores/')) {
      assert(!names.has(key));
      counts.excluded++;
      continue;
    }
    const lines = csv.trim().replace(/"(?:[^"]|"")*"/g,'').split(/\r?\n/);
    const header = lines.shift().split(',');
    await plain.context.openFiles([{name, text: async () => csv}]);
    if (!header.includes('ws_bytes')) {
      assert.match(plain.ids.error.textContent, /CSV header is incompatible/, key);
      assert(!names.has(key));
      counts.excluded++;
      continue;
    }
    const kind = header.includes('cpu_pct') ? 'profile' : header.includes('images') ? 'internal' : 'bench';
    counts[kind]++;
    assert.equal(plain.ids.error.textContent, '', key);
    assert(names.get(key).endsWith(' · ' + sources[kind]), key);
    ids.runs.value = key;
    ids.runs.onchange();
    assert.equal(ids.error.textContent, '', key);
    assert.equal(ids.name.textContent, key);
    const rows = report.rows();
    assert.equal(rows.length, lines.length, key);
    assert.deepEqual(structuredClone(rows), structuredClone(plain.rows()), key);
    samples += rows.length;
    assert.equal(ids.metric.hidden, kind !== 'profile');
    assert.equal(ids.metric.value, '0');
    ids.detail.onclick();
    assert.match(ids.range.textContent, /Resident RAM/);
    ids.plot.onpointermove({clientX: 0});
    if (kind === 'profile') {
      assert.match(ids.tip.textContent, /CPU: .*Processes:/);
      for (let i = 0; i < rows.length; i++) {
        const fields = lines[i].split(',');
        const get = column => fields[header.indexOf(column)] === '' ? null : Number(fields[header.indexOf(column)]);
        assert.deepEqual(Array.from(rows[i]), [get('ms'),get('ws_bytes'),get('private_ws_bytes'),get('commit_bytes'),
          get('host_peak_ws_bytes'),get('host_peak_commit_bytes'),get('phase'),null,get('cpu_pct'),get('tree_count')], key);
      }
      ids.plot.onpointerdown({button: 0, clientX: 150});
      ids.plot.onpointerup({clientX: 650});
      const interval = ids.meta.textContent;
      assert.equal(ids.reset.disabled, false);
      for (const metric of ['8','9']) {
        ids.metric.value = metric;
        ids.metric.onchange();
        assert.match(ids.chart['aria-label'], metric === '8' ? /CPU/ : /Processes/);
        assert.match(ids.range.textContent, /Max\.:/);
        assert.equal(ids.meta.textContent, interval);
      }
      ids.reset.onclick();
      assert.equal(ids.reset.disabled, true);
    }
  }
  assert.equal(options.length, counts.internal + counts.bench + counts.profile);
  assert(counts.internal && counts.bench && counts.profile);
  const header = vm.runInContext('profile', plain.context);
  const row = '200.5,200.5,0,0,5,2,1 2,,,123,,456,100,400,500,3,"Título,\ncon ""comillas""\ny saltos"';
  const parse = value => plain.context.parse('\ufeff' + header + '\r\n' + value);
  assert.deepEqual(Array.from(parse(row)[0]), [200.5,123,null,456,100,400,3,null,0,2]);
  assert.throws(() => parse(row.replace(',0,5,', ',NaN,5,')), /Row 2: invalid profile data/);
  assert.throws(() => parse(row.replace(',5,2,', ',5,1.5,')), /Row 2: invalid profile data/);
  assert.throws(() => parse(row.slice(0,-1)), /CSV title has an unclosed quote/);
  console.log(`OK: ${options.length} recordings, ${samples} samples`, counts);
}

async function main() {
  const dir = fs.mkdtempSync(path.join(tmpdir(), 'brisa-viewer-'));
  try {
    fs.cpSync(source, dir, {recursive: true, filter: p => fs.statSync(p).isDirectory() ||
      p.endsWith('.csv') || path.basename(p) === 'summary.json'});
    execFileSync(process.env.PYTHON || 'python', ['-B', path.join(__dirname, 'report.py'), dir, '--demo', demo], {cwd: dir});
    await check(dir);
  } finally {
    fs.rmSync(dir, {recursive: true, force: true});
  }
}
main().catch(error => {console.error(error); process.exitCode = 1;});

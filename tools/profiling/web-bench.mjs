// Run the shipped page scripts inside a private, software-rendered Edge instance.
import {spawnSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import {fileURLToPath, pathToFileURL} from 'node:url';

const repo = fileURLToPath(new URL('../../', import.meta.url));
if (process.argv.length !== 3) throw Error('Usage: node tools/profiling/web-bench.mjs <output.json>');
const output = path.resolve(process.argv[2]);
if (fs.existsSync(output)) throw Error('Choose a new output file: ' + output);
const candidates = [process.env['ProgramFiles(x86)'], process.env.ProgramFiles, process.env.LOCALAPPDATA]
  .filter(Boolean).map(dir => path.join(dir, 'Microsoft/Edge/Application/msedge.exe'));
const edge = process.env.OSFUI_EDGE_EXE || candidates.find(file => fs.existsSync(file));
if (!edge) throw Error('Microsoft Edge was not found. Set OSFUI_EDGE_EXE to its executable.');

const build = path.join(repo, 'build');
fs.mkdirSync(build, {recursive: true});
const scratch = fs.mkdtempSync(path.join(build, 'web-bench-'));
const hashes = {};
function source(name) {
  const content = fs.readFileSync(path.join(repo, name));
  hashes[name] = createHash('sha256').update(content).digest('hex');
  return content;
}

try {
  const page = path.join(scratch, 'bench.html');
  fs.writeFileSync(page, source('tools/profiling/web-bench.html'));
  fs.writeFileSync(path.join(scratch, 'bridge.js'), Buffer.concat([
    source('tools/browser_shared/bridge-core.js'), source('tools/cef_host/bridge.js')
  ]));
  for (const script of ['gamepadnav.js', 'osfui.js']) {
    fs.writeFileSync(path.join(scratch, script), source('web/' + script));
  }
  const run = spawnSync(edge, [
    '--headless=new', '--disable-gpu', '--disable-extensions', '--disable-background-mode',
    '--disable-background-networking', '--no-first-run', '--no-default-browser-check',
    '--edge-skip-compat-layer-relaunch', '--window-size=1280,900',
    '--user-data-dir=' + path.join(scratch, 'profile'), '--dump-dom', pathToFileURL(page).href
  ], {windowsHide: true, encoding: 'utf8', timeout: 60000});
  if (run.error) throw run.error;
  const record = run.stdout?.match(/<pre id="web-bench-result">([^<]+)<\/pre>/);
  if (run.status !== 0 || !record) throw Error('Edge benchmark failed. ' + (run.stderr || '').slice(-2000));
  const report = JSON.parse(record[1]);
  if (report.error) throw Error(report.error);
  report.edge_executable_sha256 = createHash('sha256').update(fs.readFileSync(edge)).digest('hex');
  report.source_sha256 = hashes;
  fs.mkdirSync(path.dirname(output), {recursive: true});
  fs.writeFileSync(output, JSON.stringify(report, null, 2) + '\n', {flag: 'wx'});
} finally {
  if (path.dirname(fs.realpathSync(scratch)) !== fs.realpathSync(build)) throw Error('Unexpected benchmark scratch path');
  fs.rmSync(scratch, {recursive: true, force: true, maxRetries: 5, retryDelay: 200});
}

#!/usr/bin/env node
// Runs the Tureen CLI. On first use it downloads SHA256SUMS, checks its
// minisign signature with the key pinned in release.json (with the minisign
// program, which must be on PATH), checks that SHA256SUMS belongs to this
// version, then checks the SHA-256 of the CLI. The verified binary is cached
// per user and its hash is checked again before every run.
//   TUREEN_INSTALL_BASE_URL  mirror that serves the same release files
//   TUREEN_NPM_CACHE         cache directory
'use strict';
const { spawnSync } = require('node:child_process');
const crypto = require('node:crypto');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { fileURLToPath } = require('node:url');

const release = require('../release.json');

function fail(message) {
  throw new Error(message);
}

function sha256(file) {
  return crypto.createHash('sha256').update(fs.readFileSync(file)).digest('hex');
}

async function download(url, dest) {
  if (url.startsWith('file://')) {
    fs.copyFileSync(fileURLToPath(url), dest);
    return;
  }
  if (!/^https?:\/\//.test(url)) fail(`unsupported download URL: ${url}`);
  const res = await fetch(url, { redirect: 'follow' });
  if (!res.ok) fail(`cannot download ${url}: HTTP ${res.status}`);
  fs.writeFileSync(dest, Buffer.from(await res.arrayBuffer()));
}

function cacheDir() {
  if (process.env.TUREEN_NPM_CACHE) return process.env.TUREEN_NPM_CACHE;
  const base = process.platform === 'win32'
    ? (process.env.LOCALAPPDATA || path.join(os.homedir(), 'AppData', 'Local'))
    : (process.env.XDG_CACHE_HOME || path.join(os.homedir(), '.cache'));
  return path.join(base, 'tureen', 'npm');
}

async function install(asset, dir, bin) {
  const base = (process.env.TUREEN_INSTALL_BASE_URL || release.baseUrl).replace(/\/+$/, '');
  const tmp = fs.mkdtempSync(path.join(dir, '.download-'));
  try {
    const sums = path.join(tmp, 'SHA256SUMS');
    process.stderr.write(`tureen (npm): downloading tureen ${release.version} from ${base}\n`);
    await download(`${base}/SHA256SUMS`, sums);
    await download(`${base}/SHA256SUMS.minisig`, `${sums}.minisig`);
    const check = spawnSync('minisign', ['-V', '-q', '-P', release.publicKey, '-m', sums], { stdio: 'inherit' });
    if (check.error && check.error.code === 'ENOENT') {
      fail('minisign is required to verify the download (https://jedisct1.github.io/minisign/)');
    }
    if (check.status !== 0) fail('SHA256SUMS is not signed by the pinned release key; nothing was installed');
    let expected = null;
    let forVersion = false;
    for (const line of fs.readFileSync(sums, 'utf8').split('\n')) {
      const m = /^([0-9a-f]{64}) {2}(\S+)$/.exec(line);
      if (!m) continue;
      if (m[2] === asset) expected = m[1];
      if (m[2].startsWith(`origin/v${release.version}/`)) forVersion = true;
    }
    if (!forVersion) fail(`the signed SHA256SUMS is not for version ${release.version}; nothing was installed`);
    if (!expected) fail(`SHA256SUMS does not list ${asset}`);
    const file = path.join(tmp, path.basename(bin));
    await download(`${base}/${path.posix.basename(asset)}`, file);
    if (sha256(file) !== expected) fail(`${path.basename(bin)} does not match the signed SHA256SUMS; nothing was installed`);
    fs.chmodSync(file, 0o755);
    fs.writeFileSync(`${bin}.sha256`, `${expected}\n`);
    fs.renameSync(file, bin);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
}

async function main() {
  const key = `${process.platform}-${process.arch}`;
  const asset = release.assets[key];
  if (!asset) fail(`no tureen ${release.version} build is published for ${key}`);
  const dir = path.join(cacheDir(), release.version);
  fs.mkdirSync(dir, { recursive: true });
  const bin = path.join(dir, process.platform === 'win32' ? 'tureen.exe' : 'tureen');
  let expected = null;
  try {
    expected = fs.readFileSync(`${bin}.sha256`, 'utf8').trim();
  } catch {
    expected = null;
  }
  if (!expected || !fs.existsSync(bin)) {
    await install(asset, dir, bin);
    expected = fs.readFileSync(`${bin}.sha256`, 'utf8').trim();
  }
  if (sha256(bin) !== expected) fail(`${bin} changed after it was verified; delete ${dir} to download it again`);
  const run = spawnSync(bin, process.argv.slice(2), { stdio: 'inherit' });
  if (run.error) fail(`cannot run ${bin}: ${run.error.message}`);
  if (run.signal) process.kill(process.pid, run.signal);
  process.exit(run.status === null ? 1 : run.status);
}

main().catch((e) => {
  process.stderr.write(`tureen (npm): ${e && e.message ? e.message : String(e)}\n`);
  process.exit(1);
});

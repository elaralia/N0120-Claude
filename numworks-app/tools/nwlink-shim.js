// Node >=21 makes globalThis.navigator a read-only getter. nwlink@0.0.16 does
// `global.navigator = {...}` at load, which throws on modern Node. Redefine it
// as a writable data property before loading nwlink, then run its CLI.
Object.defineProperty(globalThis, 'navigator', {
  value: {}, writable: true, configurable: true, enumerable: false,
});
const path = require('path');
// Locate the nwlink dist that npx unpacked.
const { execSync } = require('child_process');
const VERSION = process.env.NWLINK_VERSION || 'nwlink@0.0.16';
function findDist() {
  try {
    return execSync(
      "ls -d $HOME/.npm/_npx/*/node_modules/nwlink/dist/index.js 2>/dev/null | head -1",
      { encoding: 'utf8' }).trim();
  } catch (_) { return ''; }
}
let dist = process.env.NWLINK_DIST || findDist();
if (!dist) {
  // Prime the npx cache. The CLI itself crashes on modern Node, but npx has
  // already downloaded the package by then, which is all we need.
  try {
    execSync(`npx --yes -- ${VERSION} --help`,
             { stdio: 'ignore', encoding: 'utf8' });
  } catch (_) { /* expected crash; package is now cached */ }
  dist = findDist();
}
if (!dist) {
  console.error('nwlink-shim: could not locate or fetch ' + VERSION);
  process.exit(1);
}
const cli = require(dist);
cli(process.argv); // [node, shim.js, subcommand, ...args]

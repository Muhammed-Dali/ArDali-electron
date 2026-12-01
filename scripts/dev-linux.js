'use strict';

const { spawnSync } = require('child_process');
const path = require('path');
const fs = require('fs');

const rootDir = path.resolve(__dirname, '..');
const buildDir = path.join(rootDir, 'build');

const run = (cmd, args) => {
  console.log(`[BUILD] ${cmd} ${args.join(' ')}`);
  const result = spawnSync(cmd, args, { cwd: rootDir, stdio: 'inherit' });
  if (result.status !== 0) {
    console.error(`[ERROR] Komut başarısız oldu (çıkış kodu: ${result.status})`);
    process.exit(result.status || 1);
  }
};

// Build the Gecko-only application; display selection belongs to the backend.
run(path.join(rootDir, 'scripts', 'build-dalinira.sh'), []);
const env = { ...process.env };

// 3. Isolated development configuration sandbox so system-installed DaliNira is never corrupted.
// The same profile as scripts/dev-linux.sh, outside the disposable build tree.
const devConfigDir = path.join(process.env.XDG_CONFIG_HOME || path.join(process.env.HOME || '', '.config'), 'dalinira-dev-profile');
if (!fs.existsSync(devConfigDir)) {
  fs.mkdirSync(devConfigDir, { recursive: true, mode: 0o700 });
  const userConf = path.join(process.env.HOME || '', '.config', 'DaliNira');
  if (fs.existsSync(userConf)) {
    try {
      fs.cpSync(userConf, path.join(devConfigDir, 'DaliNira'), { recursive: true });
    } catch (_) {}
  }
}
env.XDG_CONFIG_HOME = devConfigDir;

const binaryPath = path.join(buildDir, 'dalinira-browser');
console.log(`[START] Tarayıcı başlatılıyor: ${binaryPath}`);

const child = spawnSync(binaryPath, [], {
  cwd: buildDir,   // Run from build dir so runtime artifacts don't pollute the source tree
  env,
  stdio: 'inherit'
});

process.exit(child.status || 0);

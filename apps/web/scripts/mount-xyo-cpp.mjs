import { cpSync, existsSync, rmSync } from 'node:fs';
import { fileURLToPath } from 'node:url';

const webRoot = fileURLToPath(new URL('..', import.meta.url));
const docsDist = fileURLToPath(new URL('../../xyo-cpp-docs/dist', import.meta.url));
const target = `${webRoot}/dist/xyo-cpp`;

if (!existsSync(docsDist)) {
  console.warn('apps/xyo-cpp-docs/dist not found; skipping /xyo-cpp mount. Run `pnpm --filter xyo-cpp-docs build` first.');
  process.exit(0);
}

rmSync(target, { recursive: true, force: true });
cpSync(docsDist, target, { recursive: true });
console.log('Mounted apps/xyo-cpp-docs/dist at dist/xyo-cpp');

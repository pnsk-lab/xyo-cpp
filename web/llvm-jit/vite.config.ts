import { defineConfig } from 'vite-plus';

export default defineConfig({
  base: './',
  build: {
    target: 'es2022',
    rollupOptions: {
      input: { main: 'index.html', playground: 'playground.html' },
    },
  },
  server: { host: '127.0.0.1', headers: {
    'Cross-Origin-Opener-Policy': 'same-origin',
    'Cross-Origin-Embedder-Policy': 'require-corp',
  } },
  pack: {
    entry: {
      index: 'src/lib.ts',
      'player-worker': 'src/player-worker.ts',
      worker: 'src/worker.ts',
    },
    format: ['esm'],
    dts: { entry: 'src/lib.ts' },
    sourcemap: true,
    minify: false,
    outDir: 'dist-lib',
    noExternal: ['fflate'],
    platform: 'browser',
  },
});

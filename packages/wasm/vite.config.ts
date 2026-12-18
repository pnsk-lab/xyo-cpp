import { defineConfig } from 'vite-plus'

export default defineConfig({
  fmt: {
    semi: false,
    singleQuote: true,
  },
  resolve: {
    alias: {
      'node:zlib': new URL('./src/playground/node-zlib.ts', import.meta.url).pathname,
      '@resvg/resvg-js': new URL('./src/playground/resvg-browser.ts', import.meta.url).pathname,
    },
  },
})

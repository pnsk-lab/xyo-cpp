import { defineConfig } from 'vite-plus';

export default defineConfig({
  fmt: {
    ignorePatterns: ['packages/xyo-cpp/third_party/**', 'packages/xyo-cpp/tests/**'],
  },
  lint: {
    ignorePatterns: ['packages/xyo-cpp/third_party/**', 'packages/xyo-cpp/tests/**'],
  },
});

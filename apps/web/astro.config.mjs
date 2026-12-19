// @ts-check
import { defineConfig } from 'astro/config';
import starlight from '@astrojs/starlight';
import tailwindcss from '@tailwindcss/vite';

export default defineConfig({
  site: 'https://pnsk-lab.github.io',
  base: '/',
  vite: {
    plugins: [tailwindcss()],
  },
  integrations: [
    starlight({
      title: 'xyo-cpp',
      description: 'Scratch 3 ランタイム（C++20 / LLVM JIT）',
      customCss: ['./src/styles/geometric.css', './src/styles/motion.css'],
      components: { Header: './src/components/DocHeader.astro' },
      head: [
        { tag: 'link', attrs: { rel: 'preconnect', href: 'https://fonts.googleapis.com' } },
        { tag: 'link', attrs: { rel: 'preconnect', href: 'https://fonts.gstatic.com', crossorigin: 'anonymous' } },
        { tag: 'link', attrs: { rel: 'stylesheet', href: 'https://fonts.googleapis.com/css2?family=Geist:wght@400;500;550;600;650;700&family=Geist+Mono:wght@400;500&family=Noto+Sans+JP:wght@400;500;600;700&display=swap' } },
      ],
      defaultLocale: 'ja',
      locales: { root: { label: '日本語', lang: 'ja' } },
      social: [{ icon: 'github', label: 'GitHub', href: 'https://github.com/pnsk-lab/xyo-cpp' }],
      sidebar: [
        { label: 'はじめに', items: ['xyo-cpp/getting-started', 'xyo-cpp/installation', 'xyo-cpp/benchmarks'] },
        { label: 'Playground', link: '/xyo-cpp/playground/' },
        {
          label: 'ユーザーガイド',
          items: [
            'xyo-cpp/guide/cli',
            'xyo-cpp/guide/execution',
            'xyo-cpp/guide/aot',
            'xyo-cpp/guide/optimizations',
            'xyo-cpp/guide/optimization',
            'xyo-cpp/guide/scratch-blocks',
            'xyo-cpp/reference/running',
          ],
        },
        { label: '内部構造', items: ['xyo-cpp/architecture/overview', 'xyo-cpp/architecture/wasm', 'xyo-cpp/reference/design'] },
        {
          label: '開発者向け',
          items: [
            'xyo-cpp/development/testing',
            'xyo-cpp/reference/scratch-bench',
            'xyo-cpp/reference/scratch-divergences',
            'xyo-cpp/reference/wasm',
          ],
        },
        {
          label: '研究・実験記録',
          collapsed: true,
          items: [{ autogenerate: { directory: 'xyo-cpp/research' } }],
        },
      ],
    }),
  ],
});

// Rasterize SVG costumes before starting AOT execution. SVG is loaded as an
// isolated image, NEVER inserted as active DOM; the same straight RGBA bitmap
// is consumed by SDL display, effects, hit testing and pen stamps.
(function (root) {
  'use strict';
  const MAX_SIDE = 8192;
  const MAX_PIXELS = 64 * 1024 * 1024;
  async function prepare(module, manifest) {
    if (!manifest || manifest.version !== 1 || !Array.isArray(manifest.assets))
      throw new Error('SVG manifest format is invalid');
    const bitmaps = Object.create(null);
    const summary = {ready: 0, failed: 0, skipped: 0};
    if (document.fonts && document.fonts.ready) await document.fonts.ready;
    // Sequential decoding avoids peak memory from many simultaneous canvases.
    for (const asset of manifest.assets) {
      if (!asset || typeof asset.name !== 'string' || typeof asset.source !== 'string' ||
          typeof asset.scale !== 'number' || !Number.isFinite(asset.scale) || asset.scale <= 0)
        throw new Error('SVG asset metadata is invalid');
      if (Object.hasOwn(bitmaps, asset.name)) throw new Error('duplicate SVG asset');
      let url;
      try {
        const xml = new DOMParser().parseFromString(asset.source, 'image/svg+xml');
        const svg = xml.documentElement;
        if (xml.querySelector('parsererror') || !svg || svg.localName !== 'svg')
          throw new Error('invalid SVG XML');
        if (svg.namespaceURI && svg.namespaceURI !== 'http://www.w3.org/2000/svg')
          throw new Error('invalid SVG namespace');
        if (!svg.getAttribute('xmlns')) svg.setAttribute('xmlns', 'http://www.w3.org/2000/svg');
        const rawViewBox = svg.getAttribute('viewBox');
        let viewBox = null;
        if (rawViewBox !== null) {
          viewBox = rawViewBox.trim().split(/[\s,]+/).map(Number);
          if (viewBox.length !== 4 || !viewBox.every(Number.isFinite) || viewBox[2] <= 0 || viewBox[3] <= 0)
            throw new Error('invalid SVG viewBox');
        }
        const widthAttr = svg.getAttribute('width'), heightAttr = svg.getAttribute('height');
        const absolute = value => value !== null && value.trim() !== '' && !value.includes('%');
        if (!absolute(widthAttr) || !absolute(heightAttr)) {
          if (!viewBox) {
            // Keep NanoSVG's existing shape-bounds fallback for dimensionless
            // legacy files. Never invent the browser's default 300x150 size.
            ++summary.skipped;
            console.warn('xyo: SVG has no explicit size/viewBox, retaining shape decoder: ' + asset.name);
            continue;
          }
          svg.setAttribute('width', String(viewBox[2]));
          svg.setAttribute('height', String(viewBox[3]));
        }
        const source = new XMLSerializer().serializeToString(svg);
        url = URL.createObjectURL(new Blob([source], {type: 'image/svg+xml'}));
        const image = new Image();
        image.src = url;
        await image.decode();
        // SVGLength handles px/pt/cm/etc. Preserve the logical extent rather
        // than rounding it to naturalWidth before computing raster size.
        const w = svg.width?.baseVal?.value || image.naturalWidth;
        const h = svg.height?.baseVal?.value || image.naturalHeight;
        const width = Math.ceil(w * asset.scale), height = Math.ceil(h * asset.scale);
        if (!Number.isFinite(w) || !Number.isFinite(h) || w <= 0 || h <= 0 ||
            !Number.isSafeInteger(width) || !Number.isSafeInteger(height) ||
            width <= 0 || height <= 0 || width > MAX_SIDE || height > MAX_SIDE ||
            width * height > MAX_PIXELS)
          throw new Error('SVG raster size is invalid or exceeds renderer limits');
        const canvas = document.createElement('canvas');
        canvas.width = width; canvas.height = height;
        const context = canvas.getContext('2d', {willReadFrequently: true});
        if (!context) throw new Error('SVG canvas context is unavailable');
        context.setTransform(asset.scale, 0, 0, asset.scale, 0, 0);
        context.drawImage(image, 0, 0, w, h);
        const pixels = context.getImageData(0, 0, width, height).data;
        bitmaps[asset.name] = {width, height, scale: asset.scale, pixels,
          viewBoxX: viewBox ? viewBox[0] : 0, viewBoxY: viewBox ? viewBox[1] : 0,
          logicalWidth: viewBox ? viewBox[2] : w, logicalHeight: viewBox ? viewBox[3] : h};
        // Release canvas GPU/backing memory; ImageData has its own storage.
        canvas.width = canvas.height = 0;
        ++summary.ready;
      } catch (error) {
        bitmaps[asset.name] = {failed: true};
        ++summary.failed;
        console.warn('xyo: SVG decode failed: ' + asset.name + ': ' + error.message);
      } finally {
        if (url) URL.revokeObjectURL(url);
      }
    }
    module.xyoSvgBitmaps = bitmaps;
    module.xyoSvgSummary = summary;
    return summary;
  }
  root.xyoPrepareSvgAssets = prepare;
})(globalThis);

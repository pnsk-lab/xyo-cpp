/** WebGPU presentation/composition of the authoritative xyo SDL stage.
 *
 * The Scratch pixels are still produced by xyo's exact SDL renderer on a
 * hidden OffscreenCanvas. This class owns the final stage composition and
 * presentation: snapshot that renderer output, upload it as a texture, and
 * render the stage quad through WGSL/WebGPU. Keeping this boundary in WebGPU
 * avoids reimplementing Scratch raster semantics in TypeScript while moving
 * the visible composition/presentation path off Canvas2D.
 */
export class WebGPUStageCompositor {
  private texture: GPUTexture | undefined;
  private textureWidth = 0;
  private textureHeight = 0;
  lastError = '';
  lastValidationError = '';
  lastCompositionCenter = '';
  lastValidationMismatches = -1;
  private validated = false;

  private constructor(
    private readonly device: GPUDevice,
    private readonly context: GPUCanvasContext,
    private readonly pipeline: GPURenderPipeline,
    private readonly sampler: GPUSampler,
    private readonly format: GPUTextureFormat,
    private readonly validate: boolean,
  ) {}

  static async create(canvas: OffscreenCanvas, validate = false): Promise<WebGPUStageCompositor | undefined> {
    const gpu = (globalThis.navigator as Navigator | undefined)?.gpu;
    if (!gpu) return undefined;
    const adapter = await gpu.requestAdapter({ powerPreference: 'high-performance' });
    if (!adapter) return undefined;
    const device = await adapter.requestDevice();
    const context = canvas.getContext('webgpu') as GPUCanvasContext | null;
    if (!context) {
      device.destroy();
      return undefined;
    }
    const format = gpu.getPreferredCanvasFormat();
    context.configure({ device, format, alphaMode: 'premultiplied' });
    const shader = device.createShaderModule({ code: `
struct VertexOut {
  @builtin(position) position: vec4<f32>,
  @location(0) uv: vec2<f32>,
};
@vertex fn vs(@builtin(vertex_index) index: u32) -> VertexOut {
  var positions = array<vec2<f32>, 3>(vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));
  var uvs = array<vec2<f32>, 3>(vec2<f32>(0.0, 1.0), vec2<f32>(2.0, 1.0), vec2<f32>(0.0, -1.0));
  var out: VertexOut;
  out.position = vec4<f32>(positions[index], 0.0, 1.0);
  out.uv = uvs[index];
  return out;
}
@group(0) @binding(0) var stageTexture: texture_2d<f32>;
@group(0) @binding(1) var stageSampler: sampler;
@fragment fn fs(input: VertexOut) -> @location(0) vec4<f32> {
  let color = textureSample(stageTexture, stageSampler, input.uv);
  // SDL_RenderReadPixels does not guarantee meaningful alpha in the stage
  // color buffer. The Scratch stage itself is opaque; browser page alpha
  // must not turn it into a transparent/white canvas.
  return vec4<f32>(color.rgb, 1.0);
}
` });
    const pipeline = device.createRenderPipeline({
      layout: 'auto',
      vertex: { module: shader, entryPoint: 'vs' },
      fragment: { module: shader, entryPoint: 'fs', targets: [{ format }] },
      primitive: { topology: 'triangle-list' },
    });
    const sampler = device.createSampler({
      magFilter: 'nearest', minFilter: 'nearest',
      addressModeU: 'clamp-to-edge', addressModeV: 'clamp-to-edge',
    });
    const compositor = new WebGPUStageCompositor(device, context, pipeline, sampler, format, validate);
    device.addEventListener('uncapturederror', event => {
      compositor.lastError = (event as GPUUncapturedErrorEvent).error.message;
    });
    return compositor;
  }

  async presentFrame(pixels: Uint8Array, width: number, height: number): Promise<boolean> {
    if (!width || !height || pixels.length < width * height * 4) return false;
    try {
      if (!this.texture || this.textureWidth !== width || this.textureHeight !== height) {
        this.texture?.destroy();
        this.texture = this.device.createTexture({
          size: { width, height },
          format: 'rgba8unorm',
          // COPY_DST | TEXTURE_BINDING. The WebWorker TypeScript lib exposes
          // the type but not the legacy constant object; the spec bits are 2|4.
          usage: 2 | 4,
        });
        this.textureWidth = width;
        this.textureHeight = height;
      }
      const texture = this.texture;
      const rowBytes = width * 4;
      const bytesPerRow = Math.ceil(rowBytes / 256) * 256;
      let upload = pixels.subarray(0, width * height * 4);
      let padded: Uint8Array | undefined;
      if (bytesPerRow !== rowBytes) {
        padded = new Uint8Array(bytesPerRow * height);
        for (let y = 0; y < height; ++y)
          padded.set(upload.subarray(y * rowBytes, (y + 1) * rowBytes), y * bytesPerRow);
        upload = padded;
      }
      this.device.queue.writeTexture(
        { texture }, upload, { bytesPerRow, rowsPerImage: height },
        { width, height, depthOrArrayLayers: 1 },
      );
      if (this.validate && !this.validated) {
        // Validate before touching the transferable canvas. Some headless
        // WebGPU implementations invalidate external instances after canvas
        // presentation even though ordinary worker render/readback is valid.
        const readback = await this.compositionReadback(width, height);
        if (readback) {
          // Validate the complete composed RGB pixel matrix, not only a probe
          // pixel. SDL capture alpha is not semantically meaningful; this
          // compositor contract requires the output stage to be opaque.
          let mismatches = 0;
          let first = -1;
          for (let i = 0; i < width * height; ++i) {
            const bad = readback[i * 4] !== pixels[i * 4] ||
              readback[i * 4 + 1] !== pixels[i * 4 + 1] ||
              readback[i * 4 + 2] !== pixels[i * 4 + 2] ||
              readback[i * 4 + 3] !== 255;
            if (bad) {
              ++mismatches;
              if (first < 0) first = i;
            }
          }
          this.lastValidationMismatches = mismatches;
          const cx = Math.floor(width / 2), cy = Math.floor(height / 2), ci = (cy * width + cx) * 4;
          this.lastCompositionCenter = [...readback.slice(ci, ci + 4)].join(',');
          this.lastValidationError = mismatches
            ? `WebGPU composition mismatch: ${mismatches} pixels, first at ${first % width},${Math.floor(first / width)}`
            : '';
          this.validated = mismatches === 0;
        }
      }
      const encoder = this.device.createCommandEncoder();
      const view = this.context.getCurrentTexture().createView();
      const pass = encoder.beginRenderPass({
        colorAttachments: [{
          view, loadOp: 'clear', storeOp: 'store',
          clearValue: { r: 1, g: 1, b: 1, a: 1 },
        }],
      });
      pass.setPipeline(this.pipeline);
      pass.setBindGroup(0, this.device.createBindGroup({
        layout: this.pipeline.getBindGroupLayout(0),
        entries: [
          { binding: 0, resource: texture.createView() },
          { binding: 1, resource: this.sampler },
        ],
      }));
      pass.draw(3);
      pass.end();
      this.device.queue.submit([encoder.finish()]);
      return true;
    } catch (error) {
      this.lastError = String(error);
      return false;
    }
  }


  /** Render the currently uploaded stage through the same WGSL pipeline into
   * an offscreen WebGPU texture and read one pixel back. Headless/software
   * WebGPU implementations cannot always present a canvas to the compositor,
   * but this still validates the actual upload, sampler, shader, and render
   * pipeline used for presentation. */
  async compositionPixel(width: number, height: number, x: number, y: number): Promise<number[] | undefined> {
    const readback = await this.compositionReadback(width, height);
    if (!readback) return undefined;
    x = Math.max(0, Math.min(width - 1, Math.floor(x)));
    y = Math.max(0, Math.min(height - 1, Math.floor(y)));
    const offset = (y * width + x) * 4;
    return [...readback.slice(offset, offset + 4)];
  }

  /** Read back the complete logical RGBA output of the same WGSL composition
   * pipeline used for presentation. The result is tightly packed (no row
   * padding) and converted from bgra canvas backing bytes when necessary. */
  async compositionReadback(width: number, height: number): Promise<Uint8Array | undefined> {
    if (!this.texture || width <= 0 || height <= 0) return undefined;
    let target: GPUTexture | undefined;
    let buffer: GPUBuffer | undefined;
    try {
      // COPY_SRC | RENDER_ATTACHMENT; MAP_READ | COPY_DST. TypeScript's
      // worker lib does not expose the legacy constant objects reliably.
      target = this.device.createTexture({
        size: { width, height }, format: this.format, usage: 1 | 16,
      });
      const rowBytes = width * 4;
      const bytesPerRow = Math.ceil(rowBytes / 256) * 256;
      buffer = this.device.createBuffer({
        size: bytesPerRow * height, usage: 1 | 8,
      });
      const encoder = this.device.createCommandEncoder();
      const pass = encoder.beginRenderPass({
        colorAttachments: [{
          view: target.createView(), loadOp: 'clear', storeOp: 'store',
          clearValue: { r: 1, g: 1, b: 1, a: 1 },
        }],
      });
      pass.setPipeline(this.pipeline);
      pass.setBindGroup(0, this.device.createBindGroup({
        layout: this.pipeline.getBindGroupLayout(0),
        entries: [
          { binding: 0, resource: this.texture.createView() },
          { binding: 1, resource: this.sampler },
        ],
      }));
      pass.draw(3);
      pass.end();
      encoder.copyTextureToBuffer(
        { texture: target },
        { buffer, bytesPerRow, rowsPerImage: height },
        { width, height, depthOrArrayLayers: 1 },
      );
      this.device.queue.submit([encoder.finish()]);
      await buffer.mapAsync(1);
      const mapped = new Uint8Array(buffer.getMappedRange());
      const out = new Uint8Array(width * height * 4);
      for (let row = 0; row < height; ++row) {
        const src = row * bytesPerRow;
        const dst = row * rowBytes;
        out.set(mapped.subarray(src, src + rowBytes), dst);
      }
      buffer.unmap();
      // Canvas formats are logical RGBA at the shader interface, but the
      // backing bytes of bgra8unorm read back as B,G,R,A.
      if (this.format.startsWith('bgra')) {
        for (let i = 0; i < out.length; i += 4) {
          const blue = out[i]!;
          out[i] = out[i + 2]!;
          out[i + 2] = blue;
        }
      }
      return out;
    } catch (error) {
      this.lastValidationError = String(error);
      return undefined;
    } finally {
      target?.destroy();
      buffer?.destroy();
    }
  }

  destroy(): void {
    this.texture?.destroy();
    this.texture = undefined;
    try { this.context.unconfigure(); } catch { /* already unconfigured */ }
    this.device.destroy();
  }
}

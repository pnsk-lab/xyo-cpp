// index.html 用の DOM wiring。player ロジックは XyoPlayer（src/player.ts）に
// ある。vite 専用の ?worker&url import はこのファイルに閉じ込める。
import { XyoPlayer } from './player';
import workerUrl from './player-worker.ts?worker&url';
import toolWorkerUrl from './worker.ts?worker&url';

const canvas = document.querySelector<HTMLCanvasElement>('#stage')!;
const file = document.querySelector<HTMLInputElement>('#project')!;
const play = document.querySelector<HTMLButtonElement>('#play')!;
const stop = document.querySelector<HTMLButtonElement>('#stop')!;
const status = document.querySelector<HTMLElement>('#player-status')!;
const frame = document.querySelector<HTMLElement>('#player-frame')!;
const askForm = document.querySelector<HTMLFormElement>('#ask-form')!;
const askQuestion = document.querySelector<HTMLElement>('#ask-question')!;
const askAnswer = document.querySelector<HTMLInputElement>('#ask-answer')!;
const variablePanel = document.querySelector<HTMLElement>('#player-vars')!;

const params = new URLSearchParams(location.search);
const player = new XyoPlayer({
  canvas,
  workerUrl,
  toolWorkerUrl,
  gpuTrace: params.get('gpuTrace') === '1',
  validateWebgpu: params.get('validateWebgpu') === '1',
  onStatus: message => { status.textContent = message; },
  onVariables: text => { variablePanel.textContent = text; },
  onFrame: text => { frame.textContent = text; },
  onAsk: question => {
    const wasHidden = askForm.hidden;
    askForm.hidden = question === null;
    if (!askForm.hidden) {
      askQuestion.textContent = question ?? '';
      if (wasHidden) { askAnswer.value = ''; askAnswer.focus(); }
    }
  },
});
player.startLoop();

// Browser E2E probes use the worker-authoritative SDL capture rather than
// screenshots because headless WebGPU canvas presentation is platform-dependent.
(window as unknown as Record<string, unknown>).__xyoPlayerProbePixel =
  (x: number, y: number) => player.probePixel(x, y);
(window as unknown as Record<string, unknown>).__xyoPlayerProbeFrame =
  () => player.probeFrame();

play.addEventListener('click', async () => {
  if (!file.files?.[0]) { status.textContent = 'SB3を選択してください'; return; }
  play.disabled = true;
  status.textContent = 'xyo-cppのプロジェクトを読み込み中…';
  try {
    const bytes = new Uint8Array(await file.files[0].arrayBuffer());
    await player.load(bytes);
    await player.greenFlag();
    stop.disabled = false;
    status.textContent = player.mode;
  } catch (error) { status.textContent = 'エラー: ' + String(error); }
  finally { play.disabled = false; }
});
stop.addEventListener('click', async () => {
  stop.disabled = true;
  try {
    await player.stop();
    status.textContent = '停止';
  } catch (error) { status.textContent = String(error); }
});
file.addEventListener('change', () => { player.running = false; stop.disabled = true; });

askForm.addEventListener('submit', event => {
  event.preventDefault();
  void player.answer(askAnswer.value).catch(error => {
    status.textContent = '回答送信エラー: ' + String(error);
  });
});

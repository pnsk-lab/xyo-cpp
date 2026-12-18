// playground.html — pack 済みライブラリの dogfooding ページ。
// 自パッケージ名で import し、npm 利用者と同じ解決経路を通す。
// 事前に `vp pack`（bun run pack）で dist-lib を生成しておくこと。
import { createXyoPlayer } from '@xyo-cpp/browser-llvm-jit';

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
const player = createXyoPlayer({
  canvas,
  gpuTrace: params.get('gpuTrace') === '1',
  validateWebgpu: params.get('validateWebgpu') === '1',
  // このサイトは public/llvm-assets をルートで配信しているので明示する。
  // 省略時は pack 出力に同梱した dist-lib/llvm-assets が import.meta.url
  // から相対解決される（外部利用時の既定）。
  assetBase: '/llvm-assets/',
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

(window as unknown as Record<string, unknown>).__xyoPlayerProbePixel =
  (x: number, y: number) => player.probePixel(x, y);
(window as unknown as Record<string, unknown>).__xyoPlayerProbeFrame =
  () => player.probeFrame();

play.addEventListener('click', async () => {
  if (!file.files?.[0]) { status.textContent = 'SB3を選択してください'; return; }
  play.disabled = true;
  status.textContent = '読み込み中…';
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

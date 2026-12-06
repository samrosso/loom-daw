// One native call per key per frame, last value wins.
// Flush before commits so no stale preview follows.

const pending = new Map<string, () => void>();
let frame = 0;

function run() {
  frame = 0;
  flushPreviews();
}

export function flushPreviews(): void {
  if (frame !== 0) {
    cancelAnimationFrame(frame);
    frame = 0;
  }
  if (pending.size === 0) return;
  const sends = [...pending.values()];
  pending.clear();
  for (const send of sends) send();
}

export function queuePreview(key: string, send: () => void): void {
  pending.set(key, send);
  if (frame === 0) frame = requestAnimationFrame(run);
}

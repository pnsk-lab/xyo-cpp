function stepAmount(base: number, extra: number): number {
  return base + extra;
}

whenGreenFlag(async () => {
  let score = 0;
  say("xyo-mir counter", 1);

  while (score < 5) {
    moveSteps(stepAmount(6, 4));
    turnRight(15);
    score += 1;
    wait(0.1);
  }

  if (score == 5) {
    say("done", 2);
    broadcast("counter done");
  }
});

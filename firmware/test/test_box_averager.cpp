// BoxAverager のホストテスト。firmware/test/run.sh で走る。

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "BoxAverager.h"

static int gFailures = 0;

static void expect(const char* name, bool cond, const std::string& detail = "") {
  if (cond) {
    printf("ok   %s\n", name);
    return;
  }
  printf("FAIL %s%s%s\n", name, detail.empty() ? "" : " -- ", detail.c_str());
  ++gFailures;
}

static constexpr int64_t kPeriod = 10000;
static constexpr int64_t kRead = 1000;

struct Collector {
  std::vector<BoxAverager::Output> out;
  void operator()(const BoxAverager::Output& o) { out.push_back(o); }
};

static void testEveryReadPresent() {
  BoxAverager box(kPeriod, 200);
  Collector c;
  for (int64_t i = 0; i < 1000; ++i) box.push(i * kRead, static_cast<int32_t>(i), 0, 0, c);
  expect("full: 99 boxes closed", c.out.size() == 99, std::to_string(c.out.size()));
  expect("full: 10 reads per box", c.out[0].reads == 10 && c.out[98].reads == 10);
  expect("full: first box averages reads 0..9", c.out[0].x == 4);
  expect("full: box end on the grid", c.out[5].endUs == 6 * kPeriod);
}

// 1%の読みを落としても、出力の数は経過時間で決まる。
static void testDroppedReadsKeepRate() {
  BoxAverager box(kPeriod, 200);
  Collector c;
  for (int64_t i = 0; i < 100000; ++i) {
    if (i % 100 == 37) continue;
    box.push(i * kRead, 1, 2, 3, c);
  }
  expect("drop: output count follows elapsed time", c.out.size() == 9999,
         std::to_string(c.out.size()));
  bool nineOrTen = true, anyFilled = false;
  for (const auto& o : c.out) {
    nineOrTen &= o.reads == 9 || o.reads == 10;
    anyFilled |= o.filled;
  }
  expect("drop: boxes hold 9 or 10 reads", nineOrTen);
  expect("drop: no box needed filling", !anyFilled);
  expect("drop: average unaffected", c.out.back().x == 1 && c.out.back().z == 3);
}

// 遅れて来た読みは、読んだ時刻の箱に入る。
static void testLateReadsLandByTime() {
  BoxAverager box(kPeriod, 200);
  Collector c;
  for (int64_t i = 0; i < 10; ++i) box.push(i * kRead, 0, 0, 0, c);
  for (int64_t i = 0; i < 3; ++i) box.push(13 * kRead + i * 100, 100, 0, 0, c);
  box.push(2 * kPeriod, 0, 0, 0, c);
  expect("late: two boxes", c.out.size() == 2);
  expect("late: second box has only the burst", c.out[1].reads == 3 && c.out[1].x == 100);
}

static void testShortStallIsFilled() {
  BoxAverager box(kPeriod, 200);
  Collector c;
  for (int64_t i = 0; i < 10; ++i) box.push(i * kRead, 5, 5, 5, c);
  box.push(5 * kPeriod + 500, 7, 7, 7, c);
  box.push(6 * kPeriod, 7, 7, 7, c);
  expect("stall: one real + four filled + one real", c.out.size() == 6,
         std::to_string(c.out.size()));
  bool ok = true;
  for (int i = 1; i <= 4; ++i) {
    ok &= c.out[i].filled && c.out[i].reads == 0 && c.out[i].x == 5;
    ok &= c.out[i].endUs == (i + 1) * kPeriod;
  }
  expect("stall: filled boxes hold previous value on the grid", ok);
  expect("stall: grid continues after fill", c.out[5].endUs == 6 * kPeriod && !c.out[5].gapBefore);
}

static void testLongStallBreaksGrid() {
  BoxAverager box(kPeriod, 200);
  Collector c;
  for (int64_t i = 0; i < 10; ++i) box.push(i * kRead, 5, 5, 5, c);
  const int64_t resume = 300 * kPeriod + 4321;
  box.push(resume, 7, 7, 7, c);
  box.push(resume + kPeriod, 7, 7, 7, c);
  expect("gap: nothing filled", c.out.size() == 2, std::to_string(c.out.size()));
  expect("gap: first box after the stall is flagged", c.out[1].gapBefore && !c.out[0].gapBefore);
  expect("gap: grid re-anchored at resume", c.out[1].endUs == resume + kPeriod);
}

int main() {
  testEveryReadPresent();
  testDroppedReadsKeepRate();
  testLateReadsLandByTime();
  testShortStallIsFilled();
  testLongStallBreaksGrid();
  if (gFailures) {
    printf("%d failure(s)\n", gFailures);
    return 1;
  }
  return 0;
}

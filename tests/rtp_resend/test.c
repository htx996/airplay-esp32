#include "rtp_resend.h"

#include <stdint.h>
#include <stdio.h>

#define STEP 352U

static int failures;

#define CHECK(condition, message)                               \
  do {                                                          \
    if (!(condition)) {                                         \
      fprintf(stderr, "FAIL line %d: %s\n", __LINE__, message); \
      failures++;                                               \
    }                                                           \
  } while (0)

static uint32_t rtp_at(uint32_t packet) {
  return 0xfff00000U + packet * STEP;
}

static void test_collects_every_missing_run(void) {
  rtp_resend_t tracker;
  rtp_resend_range_t ranges[8];
  rtp_resend_reset(&tracker, STEP);

  for (uint32_t packet = 0; packet < 500; packet++) {
    if (packet != 100 && packet != 300 && packet != 450) {
      rtp_resend_on_packet(&tracker, (uint16_t)packet, rtp_at(packet), false);
    }
  }

  size_t count = rtp_resend_collect(&tracker, 1000, false, 0, ranges, 8);
  CHECK(count == 3, "all separated holes must be requested together");
  CHECK(ranges[0].first == 100 && ranges[0].count == 1,
        "oldest missing packet was not requested");
  CHECK(ranges[1].first == 300 && ranges[1].count == 1,
        "middle missing packet was not requested");
  CHECK(ranges[2].first == 450 && ranges[2].count == 1,
        "newest missing packet was not requested");
}

static void test_retries_and_expires_at_play_cursor(void) {
  rtp_resend_t tracker;
  rtp_resend_range_t ranges[4];
  rtp_resend_reset(&tracker, STEP);

  for (uint32_t packet = 0; packet < 200; packet++) {
    if (packet < 100 || packet >= 110) {
      rtp_resend_on_packet(&tracker, (uint16_t)packet, rtp_at(packet), false);
    }
  }

  size_t count = rtp_resend_collect(&tracker, 1000, false, 0, ranges, 4);
  CHECK(count == 1 && ranges[0].first == 100 && ranges[0].count == 10,
        "initial missing range was not requested");
  CHECK(rtp_resend_collect(&tracker, 1100, false, 0, ranges, 4) == 0,
        "range retried before the retry interval");
  CHECK(rtp_resend_collect(&tracker, 1300, false, 0, ranges, 4) == 1,
        "range was not retried after the retry interval");

  count = rtp_resend_collect(&tracker, 1600, true, rtp_at(105), ranges, 4);
  CHECK(count == 1 && ranges[0].first == 105 && ranges[0].count == 5,
        "packets already due for playback were not expired");
  CHECK(tracker.counts.expired == 5,
        "expired packet count did not match the playback cursor");
}

int main(void) {
  test_collects_every_missing_run();
  test_retries_and_expires_at_play_cursor();
  if (failures != 0) {
    fprintf(stderr, "%d check(s) failed\n", failures);
    return 1;
  }
  puts("rtp resend tests passed");
  return 0;
}

#include "../src/idle.h"
#include "../src/switch.h"
#include <cassert>

int main() {
  FeedSelection selection;
  assert(selection.accepts(0, -1, false));
  assert(!selection.accepts(1, 0, false));
  selection.select(1, 0);
  assert(selection.accepts(0, 0, true));
  assert(!selection.accepts(2, 0, false));
  assert(!selection.accepts(2, -1, false));
  assert(!selection.accepts(1, 0, true));
  selection.commit(0);
  assert(selection.target == 1 && selection.accepts(1, 0, false));
  selection.commit(1);
  assert(selection.target == -1 && !selection.accepts(0, 1, false));
  selection.select(3, 1);
  selection.select(3, 1);
  assert(selection.target == -1);
  selection.select(2, 1);
  selection.forget(2);
  assert(selection.target == -1);

  IdlePolicy idle;
  assert(!idle.canAnimate(1199999, 0));
  assert(idle.canAnimate(1200000, 0));
  assert(!idle.canAnimate(1200000, 5));
  idle.observe(1300000, true, 2000, 0);
  assert(!idle.canAnimate(3000000, 0));
  idle.observe(3000000, false, 3600, 3500);
  assert(!idle.canAnimate(4199999, 0));
  assert(idle.canAnimate(4200000, 0));
  idle.observe(4200000, false, 4800, 4795);
  assert(!idle.canAnimate(4200000, 0));
  assert(idle.canAnimate(5395000, 0));
  assert(!idle.canSleep(120000, 1, 0));
  assert(!idle.canSleep(120000, 0, 1));
  assert(idle.canSleep(120001, 1, 1));
  assert(idle.canSleep(120000, UINT32_MAX - 3, UINT32_MAX - 5));
}

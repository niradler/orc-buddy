#pragma once

// The incoming connection must supply a valid snapshot before it can own
// the display. A requested computer can be offline indefinitely.
struct FeedSelection {
  int target = -1;
  void select(int index, int current) {
    target = index == current || index == target ? -1 : index;
  }
  bool accepts(int incoming, int current, bool locked) const {
    if (incoming == current)
      return true;
    if (locked)
      return false;
    return target >= 0 ? target == incoming : current < 0;
  }
  void commit(int index) {
    if (index == target)
      target = -1;
  }
  void forget(int index) {
    if (index == target)
      target = -1;
  }
};

@0xe7c8b3d5a1f04629;

# The entropy device class.
#
# The simplest thing a device can be, and so the first class this system has: a source of bytes that
# are not predictable, with no state, no configuration and no ordering between callers.
interface Entropy {
  # Bytes from the device. Fewer than asked for is an ordinary answer -- a device supplies what it
  # has -- and the caller asks again if it needs more.
  read @0 (count :UInt32) -> (data :Data);
}

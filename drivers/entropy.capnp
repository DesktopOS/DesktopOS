@0xe7c8b3d5a1f04629;

# The entropy device class.
#
# The simplest device class: a source of unpredictable bytes with no state, configuration or
# ordering between callers.
interface Entropy {
  # Bytes from the device. Fewer than requested is normal, since a device supplies what it has; the
  # caller asks again if it needs more.
  read @0 (count :UInt32) -> (data :Data);
}

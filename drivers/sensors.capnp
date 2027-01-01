@0xa559cc01de04b4a6;

# What a device measures about itself or the machine around it. Served by the drivers whose devices
# present the "sensors" class, and gathered by Stats.sensors; see drivers/sensors.md.
interface Sensors {
  # What the device is called, for people, and everything it measures.
  #
  # Reading can wake the device or stall the machine for a moment, so ask only while someone is
  # looking at the answer. A driver may answer with figures a few seconds old to spare its device.
  # Empty while it has nothing to report, such as while its device is suspended.
  read @0 () -> (device :Text, readings :List(SensorReading));
}

# One figure. Its name is for people and unique within the device: "Ambient", "Fan".
struct SensorReading {
  name @0 :Text;
  kind @1 :SensorKind;

  # In the kind's unit. Zero for `state`, which is `text` instead.
  value @2 :Int64;
  text @3 :Text;

  # Where the device does something about it: for a temperature, where it slows down or warns; for a
  # fan, its top speed.
  hasHigh @4 :Bool;
  high @5 :Int64;

  # Where it turns itself or the machine off.
  hasCritical @6 :Bool;
  critical @7 :Int64;
}

# What a reading measures, and in what unit.
enum SensorKind {
  # Thousandths of a degree Celsius.
  temperature @0;

  # Revolutions a minute.
  fan @1;

  # Seconds.
  duration @2;

  count @3;

  # Words: what limits a processor's speed.
  state @4;

  # Thousandths of a watt.
  power @5;
}

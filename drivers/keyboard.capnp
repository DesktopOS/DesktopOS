@0xbb07d8798ded861e;

# Keys are named independently of any bus protocol. The virtio driver translates evdev codes into
# these, the PS/2 driver translates scan codes, and the USB HID driver translates usages.
enum Key {
  unknown      @0;
  a            @1;
  b            @2;
  c            @3;
  d            @4;
  e            @5;
  f            @6;
  g            @7;
  h            @8;
  i            @9;
  j            @10;
  k            @11;
  l            @12;
  m            @13;
  n            @14;
  o            @15;
  p            @16;
  q            @17;
  r            @18;
  s            @19;
  t            @20;
  u            @21;
  v            @22;
  w            @23;
  x            @24;
  y            @25;
  z            @26;
  digit0       @27;
  digit1       @28;
  digit2       @29;
  digit3       @30;
  digit4       @31;
  digit5       @32;
  digit6       @33;
  digit7       @34;
  digit8       @35;
  digit9       @36;
  grave        @37;
  minus        @38;
  equal        @39;
  leftBracket  @40;
  rightBracket @41;
  backslash    @42;
  semicolon    @43;
  apostrophe   @44;
  comma        @45;
  period       @46;
  slash        @47;
  space        @48;
  enter        @49;
  tab          @50;
  backspace    @51;
  leftShift    @52;
  rightShift   @53;
  capsLock     @54;

  # Editing keys and modifiers.
  leftControl  @55;
  rightControl @56;
  leftAlt      @57;
  rightAlt     @58;
  escape       @59;
  up           @60;
  down         @61;
  left         @62;
  right        @63;
  home         @64;
  end          @65;
  insert       @66;
  delete       @67;
  pageUp       @68;
  pageDown     @69;

  # Laptop keys that ask for the screen to be brighter or dimmer. The compositor acts on them
  # rather than passing them to windows.
  brightnessDown @70;
  brightnessUp   @71;

  # The keys beside the space bar that carry a Windows logo, called GUI keys by USB and Meta by
  # evdev. The compositor keeps them, and every key pressed while one is held, from windows: they
  # are its shortcuts for window management and standard editing requests. See services/windows.md.
  leftSuper      @72;
  rightSuper     @73;

  # Master audio controls. The compositor acts on presses and repeats and keeps them from windows.
  volumeDown     @74;
  volumeUp       @75;
}

enum KeyAction {
  release @0;
  press   @1;
  repeat  @2;
}

struct KeyEvent {
  key    @0 :Key;
  action @1 :KeyAction;
}

# One keyboard. Reads consume one shared FIFO in event order and remain pending while it is empty.
interface Keyboard {
  read @0 (count :UInt32) -> (events :List(KeyEvent));
}

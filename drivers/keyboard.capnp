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

  # Master audio controls. The compositor keeps them from windows, and acts on the volume keys'
  # presses and repeats and the mute key's presses.
  volumeDown     @74;
  volumeUp       @75;
  volumeMute     @122;

  # The key that mutes the microphone and puts it back. The compositor keeps it from windows, and
  # acts on its presses.
  microphoneMute @128;

  # What plays: play or pause, the next and previous track, and stop. The compositor keeps them from
  # windows and gives each press to a program that plays something. See services/windows.md#media-keys.
  mediaPlayPause @123;
  mediaNext      @124;
  mediaPrevious  @125;
  mediaStop      @126;

  # Opens the launcher, as a Mac keyboard's Launchpad key does. The compositor acts on it.
  launcher       @127;

  # Function keys. Few keyboards have F13 to F24, but a Copilot key sends F23 with leftSuper and
  # leftShift held.
  f1             @76;
  f2             @77;
  f3             @78;
  f4             @79;
  f5             @80;
  f6             @81;
  f7             @82;
  f8             @83;
  f9             @84;
  f10            @85;
  f11            @86;
  f12            @87;
  f13            @88;
  f14            @89;
  f15            @90;
  f16            @91;
  f17            @92;
  f18            @93;
  f19            @94;
  f20            @95;
  f21            @96;
  f22            @97;
  f23            @98;
  f24            @99;

  # The numeric keypad, reported as its own keys rather than the digits and editing keys they
  # duplicate. No driver tracks Num Lock: it is reported as a key like any other, and a program
  # that wants Num Lock's meaning keeps its state, as programs keep Caps Lock's. `kpEqual` is the
  # Mac keypad's equals key.
  numLock        @100;
  kpDivide       @101;
  kpMultiply     @102;
  kpSubtract     @103;
  kpAdd          @104;
  kpEnter        @105;
  kp0            @106;
  kp1            @107;
  kp2            @108;
  kp3            @109;
  kp4            @110;
  kp5            @111;
  kp6            @112;
  kp7            @113;
  kp8            @114;
  kp9            @115;
  kpDecimal      @116;
  kpEqual        @117;

  # Print Screen, also reported for SysRq (Alt+Print Screen). Pause, also reported for Break
  # (Ctrl+Pause). A PS/2 keyboard sends no release for Pause, so its press is followed at once by
  # a release.
  printScreen    @118;
  scrollLock     @119;
  pause          @120;

  # The key that opens a context menu, beside the right-hand Super key; USB calls it Application
  # and evdev Compose.
  menu           @121;
}

enum KeyAction {
  release @0;
  press   @1;
  repeat  @2;
}

struct KeyEvent {
  key    @0 :Key;
  action @1 :KeyAction;

  # When the interrupt that brought it arrived, in microseconds on the monotonic clock, or for a
  # repeat the driver makes itself, when it made it; zero if the driver cannot say. The compositor
  # passes it to the window the key reaches, which is how input to photon is measured; see
  # library/trace.md#input-to-photon.
  time   @2 :UInt64;
}

# One keyboard. Reads consume one shared FIFO in event order and remain pending while it is empty.
interface Keyboard {
  read @0 (count :UInt32) -> (events :List(KeyEvent));

  # Lights the keyboard's Caps Lock light, or puts it out, as the compositor's Caps Lock is; the
  # compositor, which follows Caps Lock for the seat, calls this on every keyboard when it changes and
  # on each keyboard it opens. The driver lights it again after the keyboard loses power, as across a
  # suspend, or reconnects. A keyboard without the light, or one the driver cannot reach, accepts it
  # to no effect. See drivers/README.md#keyboard-lights.
  setLights @1 (capsLock :Bool) -> ();
}

@0xc4b1e0a7d6f35e21;

# What tools/rpc_messages_test.py decodes: every shape of value a message can hold, with handle
# fields and a secret method.

using Rpc = import "/base/rpc/desktop.capnp";

interface Sample {
  enum Shade {
    light @0;
    dark @1;
  }

  struct Entry {
    name @0 :Text;
    size @1 :UInt64;
    kind :union {
      file @2 :Void;
      directory @3 :Shade;
    }
  }

  struct Options {
    count @0 :Int32 = -5;
    ratio @1 :Float64 = 1.5;
    verbose @2 :Bool = true;
    shade @3 :Shade = dark;
    position :group {
      x @4 :Int16;
      y @5 :Int16;
    }
    small @6 :List(UInt8);
  }

  open @0 (path :Text, options :Options, flags :UInt32 = 7)
      -> (directory :UInt32 $Rpc.handle(channel), entries :List(Entry), blob :Data);
  share @1 (pages :List(UInt32) $Rpc.handle(pageset), note :Text) -> ();
  password @2 (host :Text) -> (password :Text) $Rpc.secret;
  log @3 (line :Text) -> () $Rpc.oneWay;
}

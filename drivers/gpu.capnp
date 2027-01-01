@0xb98516f32530af7e;

using Rpc = import "/base/rpc/desktop.capnp";

# What a GPU's capset describes and what its contexts' submissions carry. The interface is the
# same for each; see drivers/gpu.md.
enum GpuProtocol {
  # The Venus capset, and Venus command streams.
  venus @0;
  # virgl_renderer_capset_drm for the AMDGPU context type, and Mesa's amdgpu native-context
  # commands (amdgpu_virtio_proto.h).
  amdgpuNative @1;
  # virgl_renderer_capset_drm for DesktopOS's xe context type, and the xe native context's
  # commands (<gpu/xe_native.h>).
  xeNative @2;
  # virgl_renderer_capset_drm, and Mesa's native-context commands for Apple's GPUs (asahi_proto.h).
  asahiNative @3;
}

# Native GPU resources. Protocol values describe memory and synchronization; Vulkan objects and
# device resource identifiers stay in the rendering library and driver that own them.
interface Gpu {
  # The protocol the device speaks, its capset, and the host-visible aperture available for blob
  # mappings: for the AMD driver, the frame buffer memory the caller's contexts may take.
  # `presentModifiers` are the DRM format modifiers GpuResource.present accepts besides
  # linear, most preferred first: layouts the display can scan out directly.
  capabilities @0 () -> (device :Text,
                         capsetVersion :UInt32,
                         capset :Data,
                         apertureSize :UInt64,
                         blobAlignment :UInt32,
                         maxTimelines :UInt32,
                         protocol :GpuProtocol,
                         presentModifiers :List(UInt64));

  # One rendering context. `timelines` includes timeline zero, which both protocols reserve for
  # work done off the GPU's rings. Context and resource channels are capabilities, not numeric
  # device ids.
  #
  # Where the driver allocates the context's memory from the machine's memory, it charges it to
  # the program that opened the device this connection reached (`payer` in DeviceProvider.connect,
  # services/devicemanager/device.capnp), whoever holds the channel now. See drivers/gpu.md.
  #
  # `progress` is one read-only page laid out as <gpu/progress.h>'s desktop_gpu_progress, which
  # the driver updates as this context's submissions complete.
  createContext @1 (name :Text, timelines :UInt32)
                   -> (context :UInt32 $Rpc.handle(channel) $Rpc.speaks("GpuContext"),
                       progress :UInt32 $Rpc.handle(pageset));

  # Another channel to a resource this driver serves, given `resource`, a channel to it made through
  # any connection to the driver: createBlob's, share's or an earlier adopt's. `resource` is
  # consumed. The new channel can do what resources of this connection can, so a resource drawn
  # through a gpu device is presented by adopting it through the display's accelerator. kNotFound
  # if `resource` does not lead to one of this driver's resources, and kNoCall where the driver
  # cannot share resources.
  adopt @2 (resource :UInt32 $Rpc.handle(channel) $Rpc.speaks("GpuResource"))
      -> (resource :UInt32 $Rpc.handle(channel) $Rpc.speaks("GpuResource"));

  # What of the device is powered, what keeps it on and how it is clocked, in a few lines for a
  # person to read: `gpupower` prints them. Fails where the driver has nothing to report.
  powerReport @3 () -> (report :Text);

  # The device's clocks and load now, and what each ring clients' work runs on has done since the
  # driver started, for `gpupower watch`, which samples this and differences the counts. Clocks are
  # in MHz, zero where unknown. `busy` is the percent of recent time the graphics engine was busy,
  # as the GPU's own firmware reports it, or -1. `graphicsOn` is whether the engine is powered.
  # Fails where the driver has none.
  powerSample @4 () -> (graphicsClock :UInt32, fabricClock :UInt32, busy :Int8, graphicsOn :Bool,
                        rings :List(GpuRingSample));
}

# What one of a GPU's rings has done since the driver started, where a GPU whose engines switch
# between many contexts' rings counts each engine as one. `pending` is how many submissions it
# holds. `idleNow` is how long it has been empty, in microseconds, zero while it holds work,
# since the work of `idleAfter` finished; a stretch is counted in `idle` only once it ends.
struct GpuRingSample {
  # What the driver calls the ring, such as "graphics ring" or "video decode ring".
  name @0 :Text;
  pending @1 :UInt32;
  idleNow @2 :UInt64;
  idleAfter @3 :Text;
  idle @4 :List(GpuRingIdle);
  work @5 :List(GpuRingWork);
}

# How long a ring sat empty between the work of one program, `before`, and the next submission,
# `after`'s, since the driver started. A program is named as the driver knows the maker of its
# context: the application, or empty for the driver's own work.
struct GpuRingIdle {
  before @0 :Text;
  after @1 :Text;
  count @2 :UInt64;
  microseconds @3 :UInt64;
  # How many of the stretches lasted under 0.1, 0.5, 1, 2, 5, 10 and 20 ms, and how many longer.
  lengths @4 :List(UInt64);
}

# How long one program's submissions held a ring since the driver started, as its driver measures
# it: drivers/amdgpu/README.md and drivers/intelgpu/README.md, "Watching the GPU", say how.
struct GpuRingWork {
  application @0 :Text;
  submissions @1 :UInt64;
  microseconds @2 :UInt64;
}

interface GpuContext {
  # Values are the virtio-gpu blob memory and usage flag fields. Unsupported combinations fail
  # before a resource is created. Host-only blobs have no guest backing entries.
  #
  # `commandId` is how the context's command streams will name the resource, for a caller whose
  # client numbers them itself, as a virtual machine's kernel does, and zero for the driver to
  # choose. kExists if a resource of the context has that name already, and kNoCall where only the
  # driver can choose.
  createBlob @0 (memory :UInt32, flags :UInt32, blobId :UInt64, size :UInt64, commandId :UInt32)
                -> (resource :UInt32 $Rpc.handle(channel) $Rpc.speaks("GpuResource"));

  # Answers once the command is queued to the device, before the host processes it, so a later
  # call from this client reaches the device after it. The token's low 32 bits are its sequence:
  # the submission has completed, host processing and GPU work on the timeline included, once the
  # progress page's `completed` entry for the timeline reaches it. Dependencies name completed
  # tokens from this context.
  submit @1 (command :Data, timeline :UInt8, dependencies :List(UInt64))
             -> (completion :UInt64);

  # Permanently closes the context, destroying every resource made through it. Closing the channel
  # has the same effect.
  destroy @2 () -> ();

  # Makes a resource of another context one of this context's too, so this context's command streams
  # can name it by the new channel's commandId and use its memory: how a compositor samples what a
  # client drew. `resource` is a channel to it made through any connection to this driver, and is
  # consumed. One from share or adopt can be attached after the resource has been destroyed. The
  # memory lasts until every context holding it has let it go, whatever becomes of the context that
  # made it, and never counts against this context's. The new channel cannot map the memory.
  # kNotFound if `resource` does not lead to one of this driver's buffers, and kNoCall where the
  # driver cannot share resources. `commandId` is as createBlob's.
  attach @3 (resource :UInt32 $Rpc.handle(channel) $Rpc.speaks("GpuResource"),
             commandId :UInt32)
      -> (resource :UInt32 $Rpc.handle(channel) $Rpc.speaks("GpuResource"));
}

interface GpuResource {
  # commandId is meaningful only to command streams submitted through the parent context. It is
  # not a device address, a transferable handle, or an identity outside that context.
  info @0 () -> (size :UInt64, blobId :UInt64, flags :UInt32, commandId :UInt32);

  # Maps only this resource's part of the device aperture, at least `size` from info rounded up to
  # whole pages. `cache` is a desktop::MemoryCache value; the pageset enforces it and can be revoked
  # by the driver before the range is returned to the device. A resource without the mappable flag
  # returns kAccessDenied.
  map @1 () -> (pages :UInt32 $Rpc.handle(pageset), cache :UInt32);

  # Revokes every mapping before the device is allowed to reuse the aperture range.
  unmap @2 () -> ();

  # Presents a blob directly on the display's output `output`, an identifier Display.outputs
  # gives, at the mode it is lit at. The four-plane metadata follows SET_SCANOUT_BLOB, including
  # its format values (1 is B8G8R8A8, 2 is B8G8R8X8), and 0x100, A2R10G10B10, which only a display
  # that composes wide takes (<gpu/native.h>); the first version accepts one packed plane
  # and a full-resource rectangle. kNotReady while Output.blank has the output off, or it is unlit,
  # and kInvalid for an output the display does not have.
  #
  # With `timeline` zero the blob is on the screen when this answers. Otherwise the answer means the
  # flip is queued, and `completion` is reached on that timeline of the resource's context once the
  # blob is on the screen; whatever was shown before it is then no longer read. The blob must hold
  # finished pixels when this is called. With `wait`, it answers only once the blob is on the
  # screen, for a caller that cannot read the progress page of the context that made it.
  # `modifier` is the blob's layout as a DRM format modifier: zero, DRM_FORMAT_MOD_LINEAR, or one
  # of the GPU's presentModifiers. A layout carrying compression metadata the display reads names
  # where it is: `metaOffset` bytes into the blob, the start of the modifier's second plane, with
  # rows `metaPitch` apart, that plane's pitch as Vulkan and DRM give it, which for AMD's DCC is
  # in pixels of the surface rather than bytes. Both are zero for any other layout.
  #
  # Only a channel made or adopted through a display's accelerator can present, since the screen is
  # the display's: one made through a gpu device answers kAccessDenied. See drivers/gpu.md.
  present @3 (width :UInt32, height :UInt32, format :UInt32,
              stride :UInt32, offset :UInt32, wait :Bool, modifier :UInt64, output :UInt32,
              metaOffset :UInt32, metaPitch :UInt32)
          -> (completion :UInt64, timeline :UInt32);

  # Takes the resource from its context for good, whichever channel asks. Closing the last channel
  # has the same effect. Where the driver can attach resources, channels from share and adopt keep
  # the memory until the last of them closes: it can still be attached and shared through them, and
  # `info` gives its size and a commandId of zero, while map and present answer kCanceled. Elsewhere
  # it ends for every channel.
  destroy @4 () -> ();

  # Another channel to the same resource, which may be given to someone else: whoever holds it can
  # do everything this one can. The resource lasts until destroy or until its last channel closes,
  # and its memory, where the driver can attach it, for as long as the new channel is open.
  # kNoCall where the driver cannot share resources.
  share @5 () -> (resource :UInt32 $Rpc.handle(channel) $Rpc.speaks("GpuResource"));
}

// Reads the Sound Open Firmware files installed for the XPS 13 (firmware/sof), and checks what the
// driver takes from them: the modules the speakers' pipelines are made of, the pipelines, and the
// messages that build them, against those Linux sent on the laptop; and the microphones' and the
// monitors' pipelines and messages, against how Linux lays them out.
#include "pipelines.h"
#include "soffiles.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <span>
#include <string>
#include <vector>

namespace {
using namespace desktop::intelaudio::sof;

void check(bool condition, const char *message) {
  if (!condition) {
    fprintf(stderr, "SOF files: %s\n", message);
    exit(1);
  }
}

std::vector<uint8_t> load(const char *path) {
  std::ifstream file(path, std::ios::binary);
  check(file.good(), "a file could not be opened");
  return {std::istreambuf_iterator<char>(file), {}};
}

uint32_t wordAt(const std::vector<uint8_t> &bytes, size_t index) {
  check(bytes.size() >= 4 * index + 4, "a message's payload is too short");
  return bytes[4 * index] | bytes[4 * index + 1] << 8 | bytes[4 * index + 2] << 16 |
         uint32_t{bytes[4 * index + 3]} << 24;
}

void checkWords(const Message &message, std::initializer_list<uint32_t> words, size_t from,
                const char *what) {
  size_t index = from;
  for (auto word : words) {
    if (wordAt(message.payload, index) != word) {
      fprintf(stderr, "SOF files: %s: word %zu is %#x, not %#x\n", what, index,
              wordAt(message.payload, index), word);
      exit(1);
    }
    ++index;
  }
}

void checkOrder(const std::vector<Message> &messages, std::initializer_list<uint32_t> primaries,
                const char *what) {
  check(messages.size() == primaries.size(), what);
  size_t index = 0;
  for (auto primary : primaries) {
    check(messages[index].primary == primary && !messages[index].extension, what);
    ++index;
  }
}

const Module *named(const Image &image, const char *name) {
  for (auto &module : image.modules)
    if (module.name == name)
      return &module;
  return nullptr;
}

// The module a widget's UUID names, in the firmware or its library.
const Module *moduleOf(const Image &firmware, const Image &library, const Widget &widget) {
  auto *tuple = widget.find(405);
  check(tuple, "a widget has no UUID");
  auto *module = firmware.module(tuple->uuid);
  return module ? module : library.module(tuple->uuid);
}

// The microphones' path for 16-bit stereo, from link 2's PDI 2 to the host's tag 1, beside the
// speakers' path, whose numbers it goes on from.
void checkMicrophones(std::span<const Image> images, const std::vector<uint8_t> &file,
                      Numbers numbers) {
  Topology topology;
  check(!parseTopology(file, topology), "the microphones' topology was refused");
  Path path;
  PathParams params{48000, 2, 16, 1, 1, 2, 2, false};
  if (auto reason =
          buildPath(topology, images, "alh-copier.Capture-SmartMic.0", params, numbers, path)) {
    fprintf(stderr, "SOF files: the microphones' path was refused: %s\n", reason);
    exit(1);
  }
  check(numbers.pipelines == 4, "the microphones' pipelines were not numbered after the speakers'");
  const uint32_t setup[][3] = {
      {0x11020006, 0x20000000, 28},  {0x40030003, 0x2003f, 252},   // Pipeline 41, the ALH copier,
      {0x40011002, 0x2000a, 40},     {0x44011002, 0x30000058, 88}, // the high-pass filter
      {0x40040003, 0x20015, 84},                                   // and the module copier.
      {0x11030006, 0x20000000, 28},  {0x4000100d, 0x3001e, 120},   // Pipeline 40, the beamformer,
      {0x4400100d, 0x3c90001c, 28},  {0x4400100d, 0x3c80001c, 28}, // its angle, its switch
      {0x4400100d, 0x30000314, 788},                               // and its filters,
      {0x4001100e, 0x3000a, 40},     {0x4401100e, 0x3c80001c, 28}, // the compressor
      {0x4401100e, 0x3000006c, 108}, {0x40050003, 0x30015, 84},    // and the host copier.
      {0x45030003, 0x11002, 0},      {0x45011002, 0x40003, 0},     {0x45040003, 0x100d, 0},
      {0x4500100d, 0x1100e, 0},      {0x4501100e, 0x50003, 0},
  };
  check(path.setup.size() == std::size(setup), "the microphones' setup has the wrong messages");
  for (size_t index = 0; index < std::size(setup); ++index) {
    auto &message = path.setup[index];
    if (message.primary != setup[index][0] || message.extension != setup[index][1] ||
        message.payload.size() != setup[index][2]) {
      fprintf(stderr, "SOF files: microphones' message %zu is %#x|%#x [%zu], not %#x|%#x [%u]\n",
              index, message.primary, message.extension, message.payload.size(), setup[index][0],
              setup[index][1], setup[index][2]);
      exit(1);
    }
  }
  constexpr uint32_t kMap = 0xffffff10;
  checkWords(path.setup[1],
             {8103,  384,  384,    1,   48000,   32, kMap,   1,    0,     0x1802, 48000,
              32,    kMap, 1,      0,   0x12002, 0,  0x1127, 1536, 43,    0,      1,
              0x202, 3,    0x1000, 148, 0x0101,  0,  1,      1,    0x202, 3},
             0, "the microphones' ALH copier");
  // One input pin and one output pin, each the module's own format.
  checkWords(path.setup[6], {384,     384, 0,   48000, 32,  kMap,  1,  0,    0x12002, 0x00010001,
                             0,       0,   0,   0,     384, 48000, 32, kMap, 1,       0,
                             0x12002, 0,   384, 48000, 32,  kMap,  1,  0,    0x12002},
             1, "the beamformer");
  checkWords(path.setup[8], {0x00010000, 0, 0, 0, 0, 0, 0}, 0, "the beamformer's switch");
  checkWords(path.setup[11], {0x00010000, 0, 0, 0, 0, 0, 0}, 0, "the compressor's switch");
  checkWords(path.setup[13], {384, 192,  1, 48000, 32,      kMap, 1,     0,   0x12002, 48000,
                              16,  kMap, 1, 0,     0x11002, 0,    0x100, 768, 1,       0},
             1, "the microphones' host copier");
  checkOrder(path.startHost, {0x13030003, 0x13030004}, "the microphones' host end starts wrong");
  checkOrder(path.startLink, {0x13020003, 0x13020004}, "the microphones' link end starts wrong");
  checkOrder(path.stopLink, {0x13020003}, "the microphones' link end stops wrong");
  checkOrder(path.stopHost, {0x13030003}, "the microphones' host end stops wrong");
  check(path.teardown.size() == 4 && path.teardown[1].primary == 0x46040003 &&
            path.teardown[1].extension == 0x100d,
        "the microphones' path is taken down wrong");
  checkWords(path.teardown[0], {2, 3, 2}, 0, "the microphones' reset");
}

// A monitor's path for 16-bit stereo, from the host's tag 2 to the HD Audio link's, with numbers
// the speakers' path does not have: two copiers, the first giving 32 bits.
void checkMonitors(std::span<const Image> images, const std::vector<uint8_t> &file,
                   Numbers numbers) {
  Topology topology;
  check(!parseTopology(file, topology), "the monitors' topology was refused");
  Path path;
  PathParams params{48000, 2, 16, 2, 2, 0, 0, false};
  if (auto reason = buildPath(topology, images, "host-copier.5.playback", params, numbers, path)) {
    fprintf(stderr, "SOF files: the monitors' path was refused: %s\n", reason);
    exit(1);
  }
  const uint32_t setup[][3] = {
      {0x11020001, 0x20000000, 28}, {0x40030003, 0x20015, 84}, {0x11030002, 0x20000000, 28},
      {0x40040003, 0x30015, 84},    {0x45030003, 0x40003, 0},
  };
  check(path.setup.size() == std::size(setup), "the monitors' setup has the wrong messages");
  for (size_t index = 0; index < std::size(setup); ++index) {
    auto &message = path.setup[index];
    if (message.primary != setup[index][0] || message.extension != setup[index][1] ||
        message.payload.size() != setup[index][2]) {
      fprintf(stderr, "SOF files: monitors' message %zu is %#x|%#x [%zu], not %#x|%#x [%u]\n",
              index, message.primary, message.extension, message.payload.size(), setup[index][0],
              setup[index][1], setup[index][2]);
      exit(1);
    }
  }
  constexpr uint32_t kMap = 0xffffff10;
  checkWords(path.setup[1], {192, 384,  1, 48000, 16,      kMap, 1,     0,   0x11002, 48000,
                             32,  kMap, 1, 0,     0x12002, 0,    0x001, 768, 1,       0},
             1, "the monitors' host copier");
  checkWords(path.setup[3], {384, 384,  1, 48000, 32,      kMap, 1,     0,    0x12002, 48000,
                             32,  kMap, 1, 0,     0x12002, 0,    0x801, 1536, 1,       0},
             1, "the monitors' link copier");
  checkOrder(path.startLink, {0x13030003, 0x13030004}, "the monitors' link end starts wrong");
  checkOrder(path.startHost, {0x13020003, 0x13020004}, "the monitors' host end starts wrong");
  checkOrder(path.stopHost, {0x13020003}, "the monitors' host end stops wrong");
  checkOrder(path.stopLink, {0x13030003}, "the monitors' link end stops wrong");
}
} // namespace

int main(int argc, char **argv) {
  check(argc == 6, "usage: soffiles-test <firmware> <library> <speakers> <microphones> <monitors>");
  auto firmwareFile = load(argv[1]), libraryFile = load(argv[2]), topologyFile = load(argv[3]);

  Image firmware, library;
  check(!parseImage(firmwareFile, 0, firmware), "the firmware was refused");
  check(!parseImage(libraryFile, 1, library), "the library was refused");
  check(firmware.payload.data() > firmwareFile.data() &&
            firmware.payload.data() + firmware.payload.size() ==
                firmwareFile.data() + firmwareFile.size(),
        "the firmware's payload is not what follows its extended manifest");
  check(firmware.name == "ADSPFW" && library.name == "ADSPFW", "an image's name is wrong");
  check(firmware.major == 2 && firmware.minor == 15, "the firmware's version is wrong");
  auto *copier = named(firmware, "COPIER");
  check(copier && copier->id == 3 && copier->instances > 0, "the firmware has no copier at 3");
  auto *gain = named(library, "GAIN");
  check(gain && gain->id >> 12 == 1, "the library's gain is not numbered as library 1's");
  for (auto &module : library.modules)
    check(module.id >> 12 == 1, "a library module is not numbered as library 1's");

  // A file cut short, or with another magic, is refused.
  Image refused;
  std::vector<uint8_t> cut(firmwareFile.begin(), firmwareFile.begin() + 0x2100);
  check(parseImage(cut, 0, refused), "a truncated image was taken");
  auto wrong = firmwareFile;
  wrong[0] ^= 1;
  check(parseImage(wrong, 0, refused), "an image with another magic was taken");

  Topology topology;
  if (auto reason = parseTopology(topologyFile, topology)) {
    fprintf(stderr, "SOF files: the topology was refused: %s\n", reason);
    return 1;
  }
  // The speakers' path, from the host's stream to the SoundWire link, each widget a module one of
  // the images has.
  const char *path[] = {"host-copier.2.playback",
                        "gain.20.1",
                        "mixin.20.1",
                        "mixout.21.1",
                        "gain.21.1",
                        "eqiir.21.1",
                        "eqfir.21.1",
                        "drc.21.1",
                        "module-copier.21.22",
                        "alh-copier.Playback-SmartAmp.0"};
  for (size_t index = 0; index < std::size(path); ++index) {
    auto *widget = topology.widget(path[index]);
    check(widget, "a widget of the speakers' path is missing");
    check(moduleOf(firmware, library, *widget), "a widget's module is in neither image");
    check(!widget->inputs.empty() && !widget->outputs.empty(), "a widget has no formats");
    if (index) {
      bool routed = false;
      for (auto &route : topology.routes)
        routed |= route.source == path[index - 1] && route.sink == path[index];
      check(routed, "the speakers' path is not routed in order");
    }
  }
  auto *host = topology.widget("host-copier.2.playback");
  check(host->type == kHostInput && host->pipeline == 20, "the host copier is not pipeline 20's");
  check(host->inputs.size() == 3 && host->inputs[0].depth == 16 && host->inputs[0].channels == 2 &&
            host->inputs[0].rate == 48000,
        "the host copier does not take stereo 16-bit at 48 kHz first");
  auto *alh = topology.widget("alh-copier.Playback-SmartAmp.0");
  check(alh->type == kDaiInput && alh->pipeline == 21, "the ALH copier is not pipeline 21's");
  check(alh->outputs.size() == 1 && alh->outputs[0].validDepth == 24 &&
            alh->outputs[0].formatConfig == 0x1802,
        "the ALH copier does not send 24 of 32 bits");
  auto *iir = topology.widget("eqiir.21.1");
  check(iir->controls.size() == 1 && iir->controls[0].kind == Control::kBytes &&
            iir->controls[0].data.size() == 88,
        "the IIR equalizer's coefficients are not where expected");
  auto *mixout = topology.widget("mixout.21.1");
  check(mixout->type == kMixerWidget && mixout->inputs.size() == 1,
        "the mixer's output side is not as expected");
  bool linked = false;
  for (auto &link : topology.links)
    linked |= link.name == "Playback-SmartAmp";
  check(linked, "the speakers' link is missing");

  // The speakers' path built for the stream Linux played on the laptop, 32-bit stereo at 48 kHz
  // from the host's tag 1 to link 2's PDI 3 through the link's tag 1, is what Linux sent, with the
  // first pipeline's pages counted afresh (Linux's sum kept an earlier stream's).
  std::vector<Image> images{firmware, library};
  Path playback;
  Numbers numbers;
  PathParams params{48000, 2, 32, 1, 1, 2, 3, true};
  if (auto reason =
          buildPath(topology, images, "host-copier.2.playback", params, numbers, playback)) {
    fprintf(stderr, "SOF files: the speakers' path was refused: %s\n", reason);
    return 1;
  }
  const uint32_t setup[][3] = {
      {0x11000006, 0x20000000, 28},  {0x40000003, 0x15, 84},       {0x40001013, 0x10, 64},
      {0x44001013, 0x30000018, 24},  {0x40001006, 0xa, 40},        {0x1101000e, 0x20000000, 28},
      {0x40001007, 0x1000a, 40},     {0x40011013, 0x10010, 64},    {0x44011013, 0x30000018, 24},
      {0x40001002, 0x1000a, 40},     {0x44001002, 0x30000058, 88}, {0x40001008, 0x1000a, 40},
      {0x44001008, 0x30000038, 56},  {0x4000100e, 0x1000a, 40},    {0x4400100e, 0x3c80001c, 28},
      {0x4400100e, 0x3000006c, 108}, {0x40010003, 0x10015, 84},    {0x40020003, 0x1003f, 252},
      {0x45000003, 0x1013, 0},       {0x45001013, 0x1006, 0},      {0x45001006, 0x1007, 0},
      {0x45001007, 0x11013, 0},      {0x45011013, 0x1002, 0},      {0x45001002, 0x1008, 0},
      {0x45001008, 0x100e, 0},       {0x4500100e, 0x10003, 0},     {0x45010003, 0x20003, 0},
  };
  check(playback.setup.size() == std::size(setup), "the path's setup has the wrong messages");
  for (size_t index = 0; index < std::size(setup); ++index) {
    auto &message = playback.setup[index];
    if (message.primary != setup[index][0] || message.extension != setup[index][1] ||
        message.payload.size() != setup[index][2]) {
      fprintf(stderr, "SOF files: setup message %zu is %#x|%#x [%zu], not %#x|%#x [%u]\n", index,
              message.primary, message.extension, message.payload.size(), setup[index][0],
              setup[index][1], setup[index][2]);
      return 1;
    }
  }
  constexpr uint32_t kMap = 0xffffff10;
  checkWords(playback.setup[0], {0x01000007, 0, 0, 0x00030003, 0, 8192, 73728}, 0, "pipeline 0");
  checkWords(playback.setup[5], {0x01000007, 0, 0, 0x00030003, 0, 8192, 172032}, 0, "pipeline 1");
  checkWords(playback.setup[1], {8103, 384,  384, 1, 48000,   32, kMap, 1,    0, 0x12002, 48000,
                                 32,   kMap, 1,   0, 0x12002, 0,  0,    1536, 1, 0},
             0, "the host copier");
  checkWords(
      playback.setup[2],
      {7797, 384, 384, 0, 48000, 32, kMap, 1, 0, 0x12002, 0xffffffff, 0x7fffffff, 2, 0, 200000, 0},
      0, "the first gain");
  checkWords(playback.setup[3], {0xffffffff, 0x7fffffff, 2, 0, 200000, 0}, 0, "the first volume");
  checkWords(playback.setup[4], {5111}, 0, "the mixer's input");
  checkWords(playback.setup[6], {3999}, 0, "the mixer's output");
  checkWords(playback.setup[9], {0}, 0, "the IIR equalizer");
  checkWords(playback.setup[14], {0x00010000, 0, 0, 0, 0, 0, 1}, 0, "the DRC's switch");
  checkWords(playback.setup[16], {8103, 384, 384, 1}, 0, "the module copier");
  checkWords(playback.setup[16], {0, 0xffffffff, 0, 1, 0}, 16, "the module copier's gateway");
  checkWords(playback.setup[17],
             {8103,  384,  384,    1,   48000,  32, kMap,   1,    0,     0x12002, 48000,
              32,    kMap, 1,      0,   0x1802, 0,  0x1028, 1536, 43,    0,       1,
              0x203, 3,    0x1000, 148, 0x0101, 0,  1,      1,    0x203, 3},
             0, "the ALH copier");
  check(wordAt(playback.setup[17].payload, 62) == 0,
        "the ALH copier's DMA configuration ends wrong");
  checkOrder(playback.startLink, {0x13010003, 0x13010004}, "the link's pipeline starts wrong");
  checkOrder(playback.startHost, {0x13000003, 0x13000004}, "the host's pipeline starts wrong");
  checkOrder(playback.stopHost, {0x13000003}, "the host's pipeline stops wrong");
  checkOrder(playback.stopLink, {0x13010003}, "the link's pipeline stops wrong");
  check(playback.teardown.size() == 4, "the path is taken down with the wrong messages");
  check(playback.teardown[0].primary == 0x13000002 && playback.teardown[0].extension == 1,
        "the path's pipelines are not reset together");
  checkWords(playback.teardown[0], {2, 1, 0}, 0, "the reset");
  check(playback.teardown[1].primary == 0x46001006 && playback.teardown[1].extension == 0x1007,
        "the mixer's halves are not unbound");
  check(playback.teardown[2].primary == 0x12000000 && playback.teardown[3].primary == 0x12010000,
        "the pipelines are not deleted in order");

  // The driver's own stream, 16-bit, takes the host copier's first format, in the pages and buffer
  // half the samples need.
  params.validDepth = 16;
  numbers = {};
  check(!buildPath(topology, images, "host-copier.2.playback", params, numbers, playback),
        "the speakers' path was refused for 16-bit samples");
  check(playback.setup[0].primary == 0x11000005, "the 16-bit path's first pipeline is misjudged");
  checkWords(playback.setup[1], {192, 384, 1, 48000, 16, kMap, 1, 0, 0x11002}, 1,
             "the 16-bit host copier");
  checkWords(playback.setup[1], {768}, 18, "the 16-bit host copier's buffer");
  auto taken = numbers;
  params.validDepth = 20;
  check(buildPath(topology, images, "host-copier.2.playback", params, taken, playback) &&
            taken.pipelines == numbers.pipelines,
        "a path was built for samples the host copier does not take");
  checkMicrophones(images, load(argv[4]), numbers);
  checkMonitors(images, load(argv[5]), numbers);

  // A topology cut within a widget is refused.
  Topology cutTopology;
  std::vector<uint8_t> partial(topologyFile.begin(), topologyFile.begin() + 0x200);
  check(parseTopology(partial, cutTopology), "a truncated topology was taken");
  return 0;
}

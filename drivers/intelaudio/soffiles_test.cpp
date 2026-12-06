// Reads the Sound Open Firmware files installed for the XPS 13 (firmware/sof), and checks what the
// driver takes from them: the modules the speakers' pipelines are made of, the pipelines, and the
// messages that build them, against those Linux sent on the laptop.
#include "pipelines.h"
#include "soffiles.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <initializer_list>
#include <iterator>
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
} // namespace

int main(int argc, char **argv) {
  check(argc == 4, "usage: soffiles-test <firmware> <library> <topology>");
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
  Playback playback;
  PlaybackParams params{48000, 2, 32, 1, 1, 2, 3};
  if (auto reason = buildPlayback(topology, images, "host-copier.2.playback", params, playback)) {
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
  const uint32_t start[] = {0x13010003, 0x13010004, 0x13000003, 0x13000004};
  check(playback.start.size() == std::size(start), "the path starts with the wrong messages");
  for (size_t index = 0; index < std::size(start); ++index)
    check(playback.start[index].primary == start[index] && !playback.start[index].extension,
          "the path's pipelines start in the wrong order");
  check(playback.stop.size() == 2 && playback.stop[0].primary == 0x13000003 &&
            playback.stop[1].primary == 0x13010003,
        "the path's pipelines stop in the wrong order");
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
  check(!buildPlayback(topology, images, "host-copier.2.playback", params, playback),
        "the speakers' path was refused for 16-bit samples");
  check(playback.setup[0].primary == 0x11000005, "the 16-bit path's first pipeline is misjudged");
  checkWords(playback.setup[1], {192, 384, 1, 48000, 16, kMap, 1, 0, 0x11002}, 1,
             "the 16-bit host copier");
  checkWords(playback.setup[1], {768}, 18, "the 16-bit host copier's buffer");
  params.validDepth = 20;
  check(buildPlayback(topology, images, "host-copier.2.playback", params, playback),
        "a path was built for samples the host copier does not take");

  // A topology cut within a widget is refused.
  Topology cutTopology;
  std::vector<uint8_t> partial(topologyFile.begin(), topologyFile.begin() + 0x200);
  check(parseTopology(partial, cutTopology), "a truncated topology was taken");
  return 0;
}

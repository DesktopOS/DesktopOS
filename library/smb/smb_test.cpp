/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
// The SMB client's encoding on the build machine: the SMB2 header, UTF-16, the NTLM messages
// against [MS-NLMP] 4.2.4's example, smb:// URLs and the share listing's DCE/RPC. The cryptography,
// which needs OpenSSL, is checked in the system by the suite's useSmbVectors.
#include <cstdio>
#include <smb/ntlm.h>
#include <smb/srvsvc.h>
#include <smb/url.h>
#include <smb/wire.h>
#include <string>

namespace {
int failures = 0;

void check(const char *name, bool passed) {
  if (!passed) {
    std::fprintf(stderr, "FAILED: %s\n", name);
    ++failures;
  }
}

desktop::smb::Bytes hex(std::string_view text) {
  desktop::smb::Bytes bytes;
  auto digit = [](char character) {
    return (character <= '9') ? character - '0' : (character | 0x20) - 'a' + 10;
  };
  for (size_t at = 0; at + 1 < text.size();) {
    if (text[at] == ' ') {
      ++at;
      continue;
    }
    bytes.push_back(static_cast<uint8_t>((digit(text[at]) << 4) | digit(text[at + 1])));
    at += 2;
  }
  return bytes;
}

// [MS-NLMP] 4.2.4.3's CHALLENGE_MESSAGE and its 4.2.4.1.3 "temp".
const auto kChallenge = hex("4e 54 4c 4d 53 53 50 00 02 00 00 00 0c 00 0c 00"
                            "38 00 00 00 33 82 8a e2 01 23 45 67 89 ab cd ef"
                            "00 00 00 00 00 00 00 00 24 00 24 00 44 00 00 00"
                            "06 00 70 17 00 00 00 0f 53 00 65 00 72 00 76 00"
                            "65 00 72 00 02 00 0c 00 44 00 6f 00 6d 00 61 00"
                            "69 00 6e 00 01 00 0c 00 53 00 65 00 72 00 76 00"
                            "65 00 72 00 00 00 00 00");

void header() {
  using namespace desktop::smb;
  Header written;
  written.command = Command::kRead;
  written.credits = 31;
  written.creditCharge = 2;
  written.flags = kFlagSigned;
  written.messageId = 0x123456789;
  written.treeId = 7;
  written.sessionId = 0x100000000025;
  written.signature[15] = 0xab;
  Bytes message;
  Writer writer(message);
  encode(written, writer);
  Header read;
  check("a header is 64 bytes", message.size() == kHeaderSize);
  check("a header decodes", decode(message, read));
  check("the header round-trips", (read.command == Command::kRead) && (read.credits == 31) &&
                                      (read.creditCharge == 2) && (read.messageId == 0x123456789) &&
                                      (read.treeId == 7) && (read.sessionId == 0x100000000025) &&
                                      (read.signature[15] == 0xab) && !read.async());

  // An async response carries an identifier where a sync one has the tree.
  message[16] |= kFlagResponse | kFlagAsync;
  store64(message.data() + 32, 0xfeedface);
  check("an async header decodes", decode(message, read) && read.async() && read.response() &&
                                       (read.asyncId == 0xfeedface) && !read.treeId);
  message[0] = 0xfd;
  check("a transform header is not a header", !decode(message, read));
}

void text() {
  using namespace desktop::smb;
  Bytes encoded;
  check("UTF-8 encodes", toUtf16("Aé\xf0\x9f\x99\x82", encoded));
  check("a character beyond the basic plane takes a surrogate pair",
        encoded == Bytes({0x41, 0, 0xe9, 0, 0x3d, 0xd8, 0x42, 0xde}));
  check("UTF-16 decodes", fromUtf16(encoded) == "Aé\xf0\x9f\x99\x82");
  Bytes broken;
  check("text that is not UTF-8 is refused", !toUtf16("\xc3", broken));
  check("an unpaired surrogate decodes as U+FFFD", fromUtf16(Bytes({0x00, 0xd8, 0x41, 0x00})) ==
                                                       "\xef\xbf\xbd"
                                                       "A");
}

// Names holding what SMB's cannot, which travel as the private-use characters macOS and Linux
// store in their place.
void names() {
  using namespace desktop::smb;
  auto wire = [](std::string_view path) {
    Bytes encoded;
    return toWirePath(path, encoded) ? fromUtf16(encoded) : std::string("refused");
  };
  auto back = [](std::string_view name) {
    Bytes encoded;
    return toWirePath(name, encoded) ? fromWireName(encoded) : std::string("refused");
  };
  check("a path's separators are backslashes", wire("a/b.c/d e") == "a\\b.c\\d e");
  check("reserved characters have stand-ins",
        wire("\"*:<>?\\|") == "\uf020\uf021\uf022\uf023\uf024\uf025\uf026\uf027");
  check("a space or a period has one where it ends a name",
        wire("a. b /.c./d ") == "a. b\uf028\\.c\uf029\\d\uf028");
  check("a control character has one", wire("a\nb") == "a\uf00ab");
  for (std::string_view name :
       {"12:30?", "back\\slash", "ends. ", "...", "a\tb", "\u00e9\U0001f642", "plain.txt"}) {
    check("a name comes back as it was", back(name) == name);
  }
  Bytes broken;
  check("a path that is not UTF-8 is refused", !toWirePath("\xc3", broken));
}

void ntlmMessages() {
  using namespace desktop::smb;
  using namespace desktop::smb::ntlm;

  auto negotiated = negotiate();
  check("NEGOTIATE_MESSAGE is 32 bytes and asks for extended session security",
        (negotiated.size() == 32) && (load32(negotiated.data() + 8) == 1) &&
            (load32(negotiated.data() + 12) & kNegotiateExtendedSessionSecurity));

  Challenge challenge;
  check("the example CHALLENGE_MESSAGE parses", parse(kChallenge, challenge));
  check("its server challenge",
        Bytes(challenge.serverChallenge, challenge.serverChallenge + 8) == hex("0123456789abcdef"));
  check("its target information", challenge.targetInfo == hex("02000c0044006f006d00610069006e00"
                                                              "01000c00530065007200760065007200"
                                                              "00000000"));
  std::span<const uint8_t> value;
  check("it names a domain",
        find(challenge.targetInfo, Av::kNetbiosDomain, value) && (fromUtf16(value) == "Domain"));
  check("it has no timestamp", !find(challenge.targetInfo, Av::kTimestamp, value));

  auto truncated = kChallenge;
  truncated.resize(60);
  check("a challenge whose target information is cut off is refused", !parse(truncated, challenge));

  // 4.2.4.1.3's temp, with time zero and the client challenge all 0xaa.
  const uint8_t client[8] = {0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa};
  (void)parse(kChallenge, challenge);
  check("the client blob is the example's temp",
        clientBlob(0, client, challenge.targetInfo) ==
            hex("01010000000000000000000000000000aaaaaaaaaaaaaaaa00000000"
                "02000c0044006f006d00610069006e00"
                "01000c00530065007200760065007200"
                "0000000000000000"));

  auto named = withTargetName(challenge.targetInfo, "cifs/Server");
  check("a target name is added before the end",
        find(named, Av::kTargetName, value) && (fromUtf16(value) == "cifs/Server") &&
            find(named, Av::kNetbiosComputer, value) &&
            (named.size() == challenge.targetInfo.size() + 4 + 22));

  Authenticate message;
  message.domain = "Domain";
  message.user = "User";
  message.workstation = "COMPUTER";
  message.lmResponse = hex("86c35097ac9cec102554764a57cccc19aaaaaaaaaaaaaaaa");
  message.ntResponse = hex("68cd0ab851e51c96aabc927bebef6a1c");
  Bytes built;
  check("AUTHENTICATE_MESSAGE builds", ntlm::authenticate(message, built));
  auto field = [&](size_t at) {
    auto length = load16(built.data() + at);
    auto offset = load32(built.data() + at + 4);
    return Bytes(built.begin() + offset, built.begin() + offset + length);
  };
  check("its fields name the example's payload",
        (load32(built.data() + 8) == 3) && (fromUtf16(field(28)) == "Domain") &&
            (fromUtf16(field(36)) == "User") && (fromUtf16(field(44)) == "COMPUTER") &&
            (field(12) == message.lmResponse) && (field(20) == message.ntResponse) &&
            field(52).empty() && (load32(built.data() + 60) == kClientFlags));
  check("its payload follows the fixed part", load32(built.data() + 32) == 64);
}

void urls() {
  using namespace desktop::smb;
  Location location;
  check("a share's URL parses", parse("smb://andrew@nas.local/Media/Films/2026", location) &&
                                    (location.user == "andrew") && (location.host == "nas.local") &&
                                    (location.port == kDefaultPort) &&
                                    (location.share == "Media") && (location.path == "Films/2026"));
  check("the login is the host and user",
        (location.loginHost() == "nas.local") && (location.loginUser() == "andrew"));
  check("a domain, a port and escapes",
        parse("smb://WORK;j%20doe@[fd00::1]:4455/Team%20Files//a/", location) &&
            (location.domain == "WORK") && (location.user == "j doe") &&
            (location.host == "fd00::1") && (location.port == 4455) &&
            (location.share == "Team Files") && (location.path == "a") &&
            (location.loginHost() == "[fd00::1]:4455") && (location.loginUser() == "WORK\\j doe"));
  check("a server alone", parse("smb://nas", location) && (location.host == "nas") &&
                              location.share.empty() && location.user.empty());
  check("a domain written with a backslash", parse("smb://WORK%5Cj@nas/x", location) &&
                                                 (location.domain == "WORK") &&
                                                 (location.user == "j"));
  check("a password in the URL is ignored",
        parse("smb://j:secret@nas/x", location) && (location.user == "j"));
  check("not smb", !parse("http://nas/x", location));
  check("no host", !parse("smb:///x", location));
  check("a bad port", !parse("smb://nas:99999/x", location) && !parse("smb://nas:x/y", location));
  check("a bad escape", !parse("smb://nas/a%zz", location));

  // Written back, a location parses to itself.
  Location written;
  written.domain = "WORK";
  written.user = "j@doe";
  written.host = "fd00::1";
  written.port = 4455;
  written.share = "Team Files";
  written.path = "a/b c";
  Location read;
  check("a location is written as a URL",
        written.url() == "smb://WORK;j%40doe@[fd00::1]:4455/Team%20Files/a/b%20c");
  check("a URL written parses back",
        parse(written.url(), read) && (read.domain == written.domain) &&
            (read.user == written.user) && (read.host == written.host) &&
            (read.port == written.port) && (read.share == written.share) &&
            (read.path == written.path));
  check("a server alone is written without a share",
        parse("smb://nas", read) && (read.url() == "smb://nas"));
}

void shares() {
  using namespace desktop::smb;
  auto bind = srvsvc::bind(1);
  check("the bind is 72 bytes and says so",
        (bind.size() == 72) && (load16(bind.data() + 8) == 72) && (bind[2] == 11));
  check("a bind is one whole fragment", srvsvc::complete(bind) == bind.size());

  Bytes request;
  check("the call builds", srvsvc::enumerate(2, "nas", request));
  check("it calls opnum 15 with its stub's length",
        (request[2] == 0) && (load16(request.data() + 22) == 15) &&
            (load32(request.data() + 16) == request.size() - 24));

  // A response in two fragments listing two shares, the second with no remark.
  Bytes stub;
  Writer writer(stub);
  auto string = [&](std::string_view text) {
    Bytes characters;
    (void)toUtf16(text, characters);
    characters.push_back(0);
    characters.push_back(0);
    writer.u32(static_cast<uint32_t>(characters.size() / 2));
    writer.u32(0);
    writer.u32(static_cast<uint32_t>(characters.size() / 2));
    writer.bytes(characters);
    writer.align(4);
  };
  writer.u32(1);
  writer.u32(1);
  writer.u32(0x20000);
  writer.u32(2);
  writer.u32(0x20004);
  writer.u32(2);
  writer.u32(0x20008);
  writer.u32(0);
  writer.u32(0x2000c);
  writer.u32(0x2000c);
  writer.u32(0x80000003);
  writer.u32(0);
  string("Media");
  string("Films and music");
  string("IPC$");
  writer.u32(2);
  writer.u32(0x20010);
  writer.u32(0);
  writer.u32(0);
  Bytes pdus;
  auto fragment = [&](std::span<const uint8_t> part, uint8_t flags) {
    Bytes pdu;
    Writer out(pdu);
    out.u8(5);
    out.u8(0);
    out.u8(2);
    out.u8(flags);
    out.u32(0x10);
    out.u16(static_cast<uint16_t>(24 + part.size()));
    out.u16(0);
    out.u32(2);
    out.u32(static_cast<uint32_t>(stub.size()));
    out.u16(0);
    out.u8(0);
    out.u8(0);
    out.bytes(part);
    pdus.insert(pdus.end(), pdu.begin(), pdu.end());
  };
  fragment(std::span<const uint8_t>(stub).first(40), 1);
  check("a fragment that is not the last is not complete", !srvsvc::complete(pdus));
  fragment(std::span<const uint8_t>(stub).subspan(40), 2);
  check("the last fragment completes it", srvsvc::complete(pdus) == pdus.size());
  std::vector<srvsvc::Listed> listed;
  uint32_t error = 1;
  check("the response decodes", srvsvc::shares(pdus, listed, error) && !error);
  check("it lists both shares", (listed.size() == 2) && (listed[0].name == "Media") &&
                                    (listed[0].remark == "Films and music") && !listed[0].type &&
                                    (listed[1].name == "IPC$") && listed[1].remark.empty() &&
                                    (listed[1].type == 0x80000003));
}
} // namespace

int main() {
  header();
  text();
  names();
  ntlmMessages();
  urls();
  shares();
  if (failures) {
    std::fprintf(stderr, "%d SMB check(s) failed\n", failures);
    return 1;
  }
  return 0;
}

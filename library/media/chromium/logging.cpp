// Chromium's logging and checks for the code taken from it; see include/base/logging.h.
#include <atomic>
#include <base/logging.h>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace logging {
namespace {
std::atomic<LogSeverity> least = LOGGING_WARNING;

const char *nameOf(LogSeverity severity) {
  switch (severity) {
  case LOGGING_INFO:
    return "INFO";
  case LOGGING_WARNING:
    return "WARNING";
  case LOGGING_ERROR:
    return "ERROR";
  default:
    return "FATAL";
  }
}

// The file's name, without the folders it is in.
std::string_view leaf(std::string_view file) {
  auto slash = file.rfind('/');
  return slash == std::string_view::npos ? file : file.substr(slash + 1);
}
} // namespace

LogSeverity GetMinLogLevel() { return least; }
void SetMinLogLevel(LogSeverity severity) { least = severity; }

LogMessage::LogMessage(const char *file, int line, LogSeverity severity) : severity_(severity) {
  auto name = leaf(file);
  stream_ << "[chromium " << nameOf(severity) << " " << name << ":" << line << "] ";
}

LogMessage::~LogMessage() {
  if (severity_ < least && severity_ < LOGGING_FATAL) {
    return;
  }
  stream_ << '\n';
  auto text = stream_.str();
  fwrite(text.data(), 1, text.size(), stderr);
  if (severity_ >= LOGGING_FATAL) {
    abort();
  }
}

FatalMessage::FatalMessage(const char *file, int line, const char *failed) {
  stream_ << "[chromium FATAL " << leaf(file) << ":" << line << "] Check failed: " << failed
          << ". ";
}

FatalMessage::~FatalMessage() {
  stream_ << '\n';
  auto text = stream_.str();
  fwrite(text.data(), 1, text.size(), stderr);
  abort();
}
} // namespace logging

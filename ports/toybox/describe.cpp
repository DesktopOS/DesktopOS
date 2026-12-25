/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   ls's files as a table
 *   toybox port
 **********************************************************/
#include "describe.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <ctime>
#include <description/terminal.h>
#include <new>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace {
using desktop::description::Picture;

// Text without control characters, each as the octal escape ls writes for it in a terminal.
std::string escaped(std::string_view text) {
  std::string result;
  for (auto character : text) {
    auto byte = static_cast<unsigned char>(character);
    if (byte < 0x20 || byte == 0x7f) {
      char escape[8];
      std::snprintf(escape, sizeof escape, "\\%03o", byte);
      result += escape;
    } else {
      result += character;
    }
  }
  return result;
}

std::string timeOf(const struct stat *status) {
  char text[32];
  struct tm local;
  if (!status || !localtime_r(&status->st_mtime, &local) ||
      !std::strftime(text, sizeof text, "%F %H:%M", &local)) {
    return "?";
  }
  return text;
}
} // namespace

struct file_table {
  bool details = false;
  desktop::description::Output output;

  // The cells of `ls -l`'s lines before the name, and the name.
  using Line = std::array<std::string, 7>;
  std::vector<Line> lines;

  void write() {
    static constexpr std::array<bool, 7> kRight = {false, true, false, false, true, false, false};
    Line::size_type first = details ? 0 : 6;
    std::array<size_t, 7> widths{};
    for (const auto &line : lines) {
      for (auto at = first; at < 6; ++at) {
        widths[at] = std::max(widths[at], line[at].size());
      }
    }
    for (const auto &line : lines) {
      for (auto at = first; at < 6; ++at) {
        std::string padding(widths[at] - line[at].size(), ' ');
        output.text += (kRight[at] ? padding + line[at] : line[at] + padding) + " ";
      }
      output.text += line[6] + "\n";
    }
  }
};

extern "C" {

int file_table_wanted(void) { return desktop::description::draws(STDOUT_FILENO); }

struct file_table *file_table_create(int details, const char *when, const char *sorted,
                                     int descending) {
  auto *table = new (std::nothrow) file_table;
  if (!table) {
    return nullptr;
  }
  table->details = details;
  auto &described = table->output.table;
  described.columns = {{.key = "name", .title = "Name"}};
  if (details) {
    described.columns.push_back({.key = "mode", .title = "Mode"});
    described.columns.push_back(
        {.key = "links", .title = "Links", .alignEnd = true, .numeric = true});
    described.columns.push_back({.key = "owner", .title = "Owner"});
    described.columns.push_back({.key = "group", .title = "Group"});
  }
  described.columns.push_back({.key = "size", .title = "Size", .alignEnd = true, .numeric = true});
  described.columns.push_back({.key = "time", .title = when, .numeric = true});
  described.order = {sorted, descending != 0};
  described.commands = {{.title = "Open", .command = "open", .path = true}};
  return table;
}

void file_table_add(struct file_table *table, const struct table_file *file) {
  const auto *status = file->status;
  auto folder = status && S_ISDIR(status->st_mode);
  struct stat linked;
  auto leads = folder || (status && S_ISLNK(status->st_mode) && !::stat(file->path, &linked) &&
                          S_ISDIR(linked.st_mode));

  auto name = escaped(file->name);
  if (file->target) {
    name += " -> " + escaped(file->target);
  }
  // A folder's own size says nothing of what is in it.
  std::string size = folder && !table->details ? "" : file->size;
  auto time = timeOf(status);

  desktop::description::Row row;
  std::optional<double> links, bytes, when;
  if (status) {
    links = static_cast<double>(status->st_nlink);
    when = static_cast<double>(status->st_mtime);
    if (!size.empty()) {
      bytes = static_cast<double>(status->st_size);
    }
  }
  row.cells = {name};
  row.values = {std::nullopt};
  auto count = status ? std::to_string(status->st_nlink) : "?";
  if (table->details) {
    row.cells.insert(row.cells.end(), {file->mode, count, file->owner, file->group});
    row.values.insert(row.values.end(), {std::nullopt, links, std::nullopt, std::nullopt});
  }
  row.cells.insert(row.cells.end(), {size, time});
  row.values.insert(row.values.end(), {bytes, when});
  row.picture = leads ? Picture::Folder : Picture::File;

  // A name a line of input cannot hold as it is has no command.
  std::string_view path = file->path;
  if (escaped(path) == path) {
    row.identity = path;
  }
  table->output.table.rows.push_back(std::move(row));
  table->lines.push_back({file->mode, count, file->owner, file->group, size, time, name});
}

int file_table_write(struct file_table *table) {
  table->output.table.count = table->output.table.rows.size();
  table->write();
  // None is nothing to write, as it is in text.
  auto written = table->lines.empty() ||
                 desktop::description::describe(STDOUT_FILENO, std::move(table->output));
  delete table;
  return written;
}
}

#include <algorithm>
#include <array>
#include <ctime>
#include <filesystem/name.h>
#include <iterator>
#include <map>
#include <set>
#include <ui/files/browser.h>
#include <ui/files/renaming.h>
#include <utility>

// Renaming several files at once. See library/ui/files.md#renaming-several.
namespace desktop::ui::files {
namespace {
constexpr const char *kReplace = "Replace text", *kNumber = "Number", *kDate = "Add modified date",
                     *kCapitals = "Change capitals";
constexpr const char *kAfter = "After the name", *kBefore = "Before the name";
constexpr std::array<std::pair<const char *, locale::Capitals>, 4> kStyles = {{
    {"lowercase", locale::Capitals::kNone},
    {"UPPERCASE", locale::Capitals::kAll},
    {"Capitalize Each Word", locale::Capitals::kWords},
    {"First letter only", locale::Capitals::kFirst},
}};

// The most digits a number may start with.
constexpr size_t kMostDigits = 9;

// How many bytes of `text`, from `at`, hold `sought`, or none when they do not.
size_t held(std::string_view text, size_t at, std::string_view sought, bool matchCase) {
  if (matchCase) {
    return text.substr(at).starts_with(sought) ? sought.size() : 0;
  }
  auto end = at;
  for (size_t next = 0; next < sought.size();) {
    if (end >= text.size() ||
        filesystem::nextFolded(text, end) != filesystem::nextFolded(sought, next)) {
      return 0;
    }
  }
  return end - at;
}

std::string replaced(std::string_view text, const NameRule &rule) {
  std::string result;
  for (size_t at = 0; at < text.size();) {
    if (auto length = held(text, at, rule.find, rule.matchCase)) {
      result += rule.with;
      at += length;
      continue;
    }
    // Past a whole character, so that one is never matched from its middle.
    auto next = at;
    (void)filesystem::nextFolded(text, next);
    result += text.substr(at, next - at);
    at = next;
  }
  return result;
}

std::string dateOf(uint64_t modified) {
  auto instant = static_cast<time_t>(modified);
  struct tm local = {};
  std::array<char, 16> text = {};
  if (!localtime_r(&instant, &local) ||
      !std::strftime(text.data(), text.size(), "%Y-%m-%d", &local)) {
    return {};
  }
  return text.data();
}

std::string numbered(const NameRule &rule, size_t index) {
  auto text = std::to_string(std::stoull(rule.start) + index);
  return std::string(rule.start.size() - std::min(rule.start.size(), text.size()), '0') + text;
}

// An entry's name by a rule, before asking whether it may have it.
std::string named(const Renamed &entry, size_t index, const NameRule &rule,
                  const locale::Locale &locale) {
  auto whole = leaf(entry.path);
  const bool extensions = rule.extensions && (rule.kind == NameRule::Kind::Replace ||
                                              rule.kind == NameRule::Kind::Capitals);
  auto end = extensions ? whole.size() : extensionAt(whole, entry.folder);
  auto name = whole.substr(0, end), extension = whole.substr(end);
  auto beside = [&](const std::string &name, const std::string &added) {
    return rule.before ? added + " " + name : name + " " + added;
  };
  switch (rule.kind) {
  case NameRule::Kind::Replace:
    name = rule.find.empty() ? name : replaced(name, rule);
    break;
  case NameRule::Kind::Number:
    name = beside(rule.name.empty() ? name : rule.name, numbered(rule, index));
    break;
  case NameRule::Kind::Date:
    if (auto date = entry.modified ? dateOf(entry.modified) : std::string(); !date.empty()) {
      name = beside(name, date);
    }
    break;
  case NameRule::Kind::Capitals:
    name = locale.capitalize(name, rule.capitals);
    break;
  }
  // A name that comes to nothing leaves no extension to be hidden by its dot.
  return trimmed(name).empty() ? std::string() : trimmed(name + extension);
}

// Why nothing can have a name, or empty.
std::string unusable(std::string_view name) {
  return name.empty()                               ? "Empty"
         : name.find('/') != std::string_view::npos ? "Holds a slash"
         : name == "." || name == ".."              ? "Not allowed"
         : name.size() > kMaximumName               ? "Too long"
                                                    : "";
}

struct NameLess {
  bool operator()(std::string_view left, std::string_view right) const {
    return filesystem::compareNames(left, right) < 0;
  }
};
} // namespace

bool Renamed::changes() const { return problem.empty() && name != leaf(path); }

bool follows(const NameRule &rule) {
  return rule.kind != NameRule::Kind::Number ||
         (!rule.start.empty() && rule.start.size() <= kMostDigits &&
          std::ranges::all_of(rule.start, [](char c) { return c >= '0' && c <= '9'; }));
}

void rename(std::vector<Renamed> &entries, const NameRule &rule, const locale::Locale &locale,
            const NameTaken &taken) {
  // The names in each folder that the entries have, that those keeping theirs keep, and that the
  // others would take, by how many would.
  struct Names {
    std::set<std::string, NameLess> had, kept;
    std::map<std::string, size_t, NameLess> taking;
  };
  std::map<std::string, Names> folders;
  const bool followed = follows(rule);
  for (size_t index = 0; index < entries.size(); ++index) {
    auto &entry = entries[index];
    entry.name = followed ? named(entry, index, rule, locale) : leaf(entry.path);
    entry.problem =
        rule.kind == NameRule::Kind::Date && !entry.modified ? "No date" : unusable(entry.name);
    auto &names = folders[parent(entry.path)];
    names.had.insert(leaf(entry.path));
    if (entry.changes()) {
      ++names.taking[entry.name];
    } else {
      names.kept.insert(leaf(entry.path));
    }
  }
  for (auto &entry : entries) {
    if (!entry.changes()) {
      continue;
    }
    auto folder = parent(entry.path);
    const auto &names = folders[folder];
    if (names.kept.contains(entry.name) ||
        (!names.had.contains(entry.name) && taken && taken(folder, entry.name))) {
      entry.problem = "Already exists";
    } else if (names.taking.at(entry.name) > 1) {
      entry.problem = "Same as another";
    }
  }
}

Renaming::Renaming(std::vector<Renamed> entries, locale::Locale locale, NameTaken taken)
    : entries_(std::move(entries)), locale_(std::move(locale)), taken_(std::move(taken)),
      action_(kReplace), find_({}), with_({}), name_({}), start_("1"), place_(kAfter),
      capitals_(kStyles.front().first), matchCase_(false), extensions_(false), row_(std::nullopt) {}

NameRule Renaming::rule() const {
  NameRule rule;
  const auto &action = action_.get();
  rule.kind = action == kNumber     ? NameRule::Kind::Number
              : action == kDate     ? NameRule::Kind::Date
              : action == kCapitals ? NameRule::Kind::Capitals
                                    : NameRule::Kind::Replace;
  rule.find = find_.get();
  rule.with = with_.get();
  rule.matchCase = matchCase_.get();
  rule.name = trimmed(name_.get());
  rule.start = trimmed(start_.get());
  rule.before = place_.get() == kBefore;
  for (const auto &[title, capitals] : kStyles) {
    if (capitals_.get() == title) {
      rule.capitals = capitals;
    }
  }
  rule.extensions = extensions_.get();
  return rule;
}

void Renaming::follow(bool again) {
  auto asked = rule();
  if (!again && followed_ == asked) {
    return;
  }
  rename(entries_, asked, locale_, taken_);
  followed_ = std::move(asked);
  changed_ = static_cast<size_t>(std::ranges::count_if(entries_, &Renamed::changes));
  refused_ = static_cast<size_t>(
      std::ranges::count_if(entries_, [](const Renamed &each) { return !each.problem.empty(); }));
}

std::vector<Renamed> Renaming::changes() {
  follow(true);
  std::vector<Renamed> changes;
  if (refused_ == 0) {
    std::ranges::copy_if(entries_, std::back_inserter(changes), &Renamed::changes);
  }
  return changes;
}

Popup Renaming::question(const Lifetime &owner, Action accepted, Action canceled) {
  follow();
  // Any change is followed by the next declaration.
  auto changed = Action{owner.token(), [] {}};
  auto typed = [&](const char *key, const char *hint, const State<std::string> &value) {
    return field(key, hint, value.bind(), {.compact = true, .changed = changed});
  };
  auto captioned = [](const char *key, const char *caption, std::vector<Element> controls) {
    return labelled(std::string(key) + "-row", label(std::string(key) + "-label", caption),
                    std::move(controls));
  };
  auto place = [&] {
    auto box = comboBox("place", {kAfter, kBefore}, place_.bind(), changed);
    box.width = fixed(160);
    return box;
  };
  auto extensions = [&] {
    return checkbox("extensions", "Include extensions", extensions_.bind(), changed);
  };

  auto action = comboBox("action", {kReplace, kNumber, kDate, kCapitals}, action_.bind(), changed);
  action.width = fixed(200);
  std::vector<Element> rows{captioned("action", "Action:", {std::move(action)})};
  const auto &asked = *followed_;
  switch (asked.kind) {
  case NameRule::Kind::Replace:
    rows.push_back(captioned("find", "Find:", {typed("find", "", find_)}));
    rows.push_back(captioned("with", "Replace with:", {typed("with", "", with_)}));
    rows.push_back(captioned(
        "how", "", {checkbox("case", "Match case", matchCase_.bind(), changed), extensions()}));
    break;
  case NameRule::Kind::Number: {
    auto name = typed("name", "Each item's own", name_);
    auto start = typed("start", "", start_);
    start.width = fixed(80);
    start.tooltip = "Type 001 for three digits";
    rows.push_back(captioned("name", "Name:", {std::move(name)}));
    rows.push_back(captioned("start", "Start at:", {std::move(start)}));
    rows.push_back(captioned("place", "Position:", {place()}));
    break;
  }
  case NameRule::Kind::Date:
    rows.push_back(captioned("place", "Position:", {place()}));
    break;
  case NameRule::Kind::Capitals: {
    std::vector<std::string> titles;
    for (const auto &[title, capitals] : kStyles) {
      titles.emplace_back(title);
    }
    auto style = comboBox("capitals", std::move(titles), capitals_.bind(), changed);
    style.width = fixed(200);
    rows.push_back(captioned("capitals", "Capitals:", {std::move(style)}));
    rows.push_back(captioned("how", "", {extensions()}));
    break;
  }
  }

  Table table;
  table.columns = {{"name", "Name", fill().atLeast(120)},
                   {"new", "New Name", fill().atLeast(120)},
                   {"problem", "Problem", fixed(120)}};
  table.count = entries_.size();
  table.row = [this](size_t index) {
    TableRow result;
    if (index < entries_.size()) {
      const auto &entry = entries_[index];
      result.icon = entry.folder ? Icon::Folder : Icon::File;
      result.cells = {leaf(entry.path), entry.name, entry.problem};
      result.identity = entry.path;
    }
    return result;
  };
  table.selected = row_.bind();
  table.contents = "names";
  auto list = ui::table("names", std::move(table));
  list.label = "New names";
  list.height = fill();

  auto counted = [&](size_t count) { return locale_.integer(static_cast<int64_t>(count)); };
  std::string said = !follows(asked) ? "Start at takes a number of up to 9 digits."
                     : refused_ == 1 ? "1 name cannot be used."
                     : refused_
                         ? counted(refused_) + " names cannot be used."
                         : counted(changed_) + " of " + counted(entries_.size()) + " names change.";
  auto note = label("note", std::move(said), LabelStyle::Secondary);
  note.width = fill();
  std::vector<Element> parts;
  parts.push_back(grid("rule", std::move(rows), {}, {"Replace with:"}));
  parts.push_back(std::move(list));
  parts.push_back(row("answer", {std::move(note),
                                 defaultButton("rename", "Rename", std::move(accepted),
                                               refused_ == 0 && changed_ != 0),
                                 button("keep", "Cancel", canceled)}));
  auto result = dialog("rename", "Rename " + counted(entries_.size()) + " Items",
                       column("confirm", std::move(parts)), 640, 440, canceled);
  result.focus = true;
  result.escape = true;
  result.focusOn = "find";
  return result;
}
} // namespace desktop::ui::files

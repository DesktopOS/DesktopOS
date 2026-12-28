#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What a launcher shows and how it answers keys, apart from drawing it: the tree of menus and
// actions, matching and ordering typed text, usage history, confirming destructive actions, and
// running a typed command. The Shell's launcher and every application's menu are one of these.
// Pure policy, like the compositor's shortcuts, so it is tested on the build machine. See
// library/ui/launcher.md.
namespace desktop::ui::launcher {

// One entry of the tree: a menu, which opens to list its children, an action, or a separator, a
// line between groups of a menu's entries that is never selected or found.
struct Item {
  enum class Kind : uint8_t { kMenu, kAction, kSeparator };
  Kind kind = Kind::kAction;
  std::string name;

  // How history knows it, stable across runs and unique in the tree: "apps/" and the program's
  // identity and arguments for an application, "power/sleep" for an action of the Power menu.
  std::string identity;

  // Other words it is found by, such as "reboot" for Restart.
  std::vector<std::string> keywords;

  // The keys that choose it without opening the menu, as its row shows them, such as "Super+,".
  // Only shown: an application's menu gives each row the keys its command is bound to
  // (library/ui/commands.md), and the Shell those the compositor answers.
  std::string shortcut;

  // Ordered before other rows that match as well, among those chosen as often.
  bool application = false;

  // Reached through search, it asks to be chosen twice; browsed to, it runs at once.
  bool destructive = false;

  // Whether choosing an action runs it. A disabled one is shown, but choosing it does nothing.
  bool enabled = true;

  // For an action that turns something on and off, whether it is on, which its row shows with a
  // checked box. Empty for any other.
  std::optional<bool> checked;

  // With `checked`, the action is one of a set of which one is on, as one of the Editor's keys is,
  // and its row shows a radio button instead of a box.
  bool radio = false;

  // A menu whose children take part in search from elsewhere. A menu whose contents are expensive
  // to find, or not to be shown to someone searching for something else, as the clipboard's
  // history, leaves them out, and is found itself. Typing while it is open searches it alone, its
  // matches in its own order within each tier.
  bool searched = true;

  // Whether choosing it, or a row in it for a menu, counts toward usage history. A menu whose rows
  // come and go, as copies do, keeps none.
  bool recorded = true;

  // What Ctrl+Shift+P and Shift+Delete do while its row is selected, as the clipboard's history
  // pins and forgets an entry; empty for nothing. The launcher stays open.
  std::function<void()> pin;
  std::function<void()> forget;

  std::vector<Item> children;

  // What choosing an action does.
  std::function<void()> run;

  static Item separator() { return {.kind = Kind::kSeparator}; }
};

// Adds `item` to `root`, or to the menu among root's children that `menu` names when it is not
// empty, which is made where the first item placed in it goes and known to history as
// `prefix` + "menu/" + `menu`. A `separated` item has a separator before it: before the menu's
// own row when it is the first item placed in a menu. This is how a flat list declared with a
// menu name for each entry, as a window's commands are (library/ui/commands.md#menus), becomes a
// tree.
inline void place(Item &root, Item item, const std::string &menu, bool separated,
                  const std::string &prefix = {}) {
  auto *into = &root;
  if (!menu.empty()) {
    auto identity = prefix + "menu/" + menu;
    auto found = std::ranges::find_if(root.children, [&](const Item &child) {
      return child.kind == Item::Kind::kMenu && child.identity == identity;
    });
    if (found == root.children.end()) {
      if (separated) {
        root.children.push_back(Item::separator());
        separated = false;
      }
      root.children.push_back({.kind = Item::Kind::kMenu, .name = menu, .identity = identity});
      found = root.children.end() - 1;
    }
    into = &*found;
  }
  if (separated) {
    into->children.push_back(Item::separator());
  }
  into->children.push_back(std::move(item));
}

// How often and how lately each row was chosen, which orders rows that match equally well.
class History {
public:
  struct Use {
    uint32_t count = 0;
    int64_t last = 0; // seconds since the epoch

    bool operator==(const Use &) const = default;
  };

  // The most rows remembered. Past it, the least weighty is forgotten.
  static constexpr size_t kMaximum = 256;

  // A use counts half as much for each kHalfLife seconds since the row was last chosen.
  static constexpr int64_t kHalfLife = 30 * 24 * 60 * 60;

  void record(const std::string &identity, int64_t now) {
    auto &use = uses_[identity];
    ++use.count;
    use.last = now;
    while (uses_.size() > kMaximum) {
      auto least = std::ranges::min_element(uses_, [&](const auto &left, const auto &right) {
        return weightOf(left.second, now) < weightOf(right.second, now);
      });
      uses_.erase(least);
    }
  }

  double weight(const std::string &identity, int64_t now) const {
    auto found = uses_.find(identity);
    return found == uses_.end() ? 0 : weightOf(found->second, now);
  }

  static double weightOf(const Use &use, int64_t now) {
    auto age = static_cast<double>(std::max<int64_t>(0, now - use.last));
    return use.count * std::exp2(-age / static_cast<double>(kHalfLife));
  }

  const std::map<std::string, Use> &uses() const { return uses_; }
  void restore(std::map<std::string, Use> uses) { uses_ = std::move(uses); }

private:
  std::map<std::string, Use> uses_;
};

// History's identity for a command run from the Run row, and a remembered one's text.
inline constexpr std::string_view kCommandPrefix = "run/";

// ASCII case folding, which is all program and row names need to match ignoring case.
inline char fold(char character) {
  return (character >= 'A' && character <= 'Z') ? static_cast<char>(character - 'A' + 'a')
                                                : character;
}

inline bool startsWithFolded(std::string_view text, std::string_view prefix) {
  if (prefix.size() > text.size()) {
    return false;
  }
  for (size_t index = 0; index < prefix.size(); ++index) {
    if (fold(text[index]) != fold(prefix[index])) {
      return false;
    }
  }
  return true;
}

inline bool isWordCharacter(char character) {
  return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
         (character >= '0' && character <= '9') || (static_cast<unsigned char>(character) >= 0x80);
}

// Whether a word of `text` other than its first starts with `prefix`.
inline bool laterWordStarts(std::string_view text, std::string_view prefix) {
  for (size_t index = 1; index < text.size(); ++index) {
    if (!isWordCharacter(text[index - 1]) && isWordCharacter(text[index]) &&
        startsWithFolded(text.substr(index), prefix)) {
      return true;
    }
  }
  return false;
}

// How well `query` matches a row, best first; kNone when it does not. See
// library/ui/launcher.md#matching-and-order.
enum class Tier : uint8_t { kWhole = 1, kPrefix, kWord, kKeyword, kScattered, kNone };

inline Tier match(std::string_view name, const std::vector<std::string> &keywords,
                  std::string_view query) {
  if (query.empty()) {
    return Tier::kNone;
  }
  if (name.size() == query.size() && startsWithFolded(name, query)) {
    return Tier::kWhole;
  }
  if (startsWithFolded(name, query)) {
    return Tier::kPrefix;
  }
  if (laterWordStarts(name, query)) {
    return Tier::kWord;
  }
  for (const auto &keyword : keywords) {
    if (startsWithFolded(keyword, query) || laterWordStarts(keyword, query)) {
      return Tier::kKeyword;
    }
  }
  size_t found = 0;
  for (char character : name) {
    if (found < query.size() && fold(character) == fold(query[found])) {
      ++found;
    }
  }
  return found == query.size() ? Tier::kScattered : Tier::kNone;
}

// Splits a command into words as the Run row does: by spaces, with double quotes keeping spaces in
// a word and a backslash taking the next character as it is, and nothing else expanded. An unclosed
// quote runs to the end.
inline std::vector<std::string> splitCommand(std::string_view text) {
  std::vector<std::string> words;
  std::string word;
  bool inWord = false, quoted = false;
  for (size_t index = 0; index < text.size(); ++index) {
    auto character = text[index];
    if (character == '\\' && index + 1 < text.size()) {
      word += text[++index];
      inWord = true;
    } else if (character == '"') {
      quoted = !quoted;
      inWord = true;
    } else if ((character == ' ' || character == '\t') && !quoted) {
      if (inWord) {
        words.push_back(std::move(word));
        word.clear();
        inWord = false;
      }
    } else {
      word += character;
      inWord = true;
    }
  }
  if (inWord) {
    words.push_back(std::move(word));
  }
  return words;
}

// One row the launcher shows.
struct Row {
  enum class Kind : uint8_t { kMenu, kAction, kCommand, kSeparator };
  Kind kind = Kind::kAction;
  std::string name;

  // The menus it is in, such as "Power", which a search result shows beside its name.
  std::string path;

  std::string identity;
  std::string shortcut;
  bool destructive = false;
  bool enabled = true;
  std::optional<bool> checked;
  bool radio = false;

  // The item it is, for a menu or an action; a command row has none.
  const Item *item = nullptr;

  // A command row's words.
  std::vector<std::string> command;

  bool operator==(const Row &other) const {
    return kind == other.kind && name == other.name && path == other.path &&
           identity == other.identity && shortcut == other.shortcut &&
           destructive == other.destructive && enabled == other.enabled &&
           checked == other.checked && radio == other.radio && item == other.item &&
           command == other.command;
  }
};

// The keys the launcher answers. Anything else is the search field's. kBack is not a key but the
// back button beside the field, a pointer's back button or a swipe back.
enum class Key : uint8_t {
  kUp,
  kDown,
  kHome,
  kEnd,
  kEnter,
  kLeft,
  kRight,
  kBackspace,
  kEscape,
  kBack,
  // Ctrl+Shift+P and Shift+Delete, for the selected row's Item::pin and Item::forget.
  kPin,
  kForget
};

// What an answer asks of the launcher's owner: to show the rows again, to put new text in the
// field, to close the launcher, and to run an action or a command.
struct Outcome {
  bool changed = false;
  bool close = false;
  std::optional<std::string> query;
  const Item *action = nullptr;
  // A row's Item::pin or Item::forget to run, the launcher staying open.
  std::function<void()> then;
  std::vector<std::string> command;
};

class Launcher {
public:
  explicit Launcher(Item root = {}) : root_(std::move(root)) { refresh(); }

  // Replaces the tree, as when an application is installed, keeping the open menus that still
  // exist and the selected row if it is still shown. Where it is not, as once it is forgotten, the
  // row that took its place is selected, so that the selection does not jump away.
  void setRoot(Item root) {
    std::vector<std::string> open;
    for (const auto *menu : path_) {
      open.push_back(menu->identity);
    }
    auto selected = selectedIdentity();
    auto place = selected_;
    root_ = std::move(root);
    path_.clear();
    const Item *at = &root_;
    for (const auto &identity : open) {
      auto found = std::ranges::find_if(at->children, [&](const Item &child) {
        return child.kind == Item::Kind::kMenu && child.identity == identity;
      });
      if (found == at->children.end()) {
        break;
      }
      at = &*found;
      path_.push_back(at);
    }
    refresh();
    select(selected);
    if (!selected.empty() && (path_.size() == open.size()) && (selectedIdentity() != selected)) {
      settle(place);
    }
  }

  // Offers what is typed as a command to run, in a Run row, and finds commands run before. Off
  // unless set: only the Shell's launcher runs commands.
  void setCommands(bool offered) {
    commands_ = offered;
    refresh();
  }

  // Says whether a name is an installed program, which promotes the Run row for it.
  void setInstalled(std::function<bool(std::string_view)> installed) {
    installed_ = std::move(installed);
  }

  History &history() { return history_; }
  const History &history() const { return history_; }

  const std::vector<Row> &rows() const { return rows_; }
  size_t selected() const { return selected_; }
  const std::string &query() const { return query_; }

  // The destructive row awaiting its second Enter, if any.
  const std::string &confirming() const { return confirming_; }

  // The names of the menus open, outermost first: empty at the top.
  std::vector<std::string> path() const {
    std::vector<std::string> names;
    for (const auto *menu : path_) {
      names.push_back(menu->name);
    }
    return names;
  }

  // The search field's text changed.
  bool type(std::string query, int64_t now) {
    if (query == query_) {
      return false;
    }
    query_ = std::move(query);
    now_ = now;
    confirming_.clear();
    refresh();
    selected_ = 0;
    return true;
  }

  // Back to the top, empty, as the launcher opens.
  void reset(int64_t now) {
    path_.clear();
    query_.clear();
    confirming_.clear();
    now_ = now;
    refresh();
    selected_ = 0;
  }

  // Opens the menu among the top level's that `identity` names, from the top, as a key that opens
  // the launcher at it does. False, at the top, when there is none.
  bool openMenu(std::string_view identity, int64_t now) {
    reset(now);
    auto found = std::ranges::find_if(root_.children, [&](const Item &child) {
      return child.kind == Item::Kind::kMenu && child.identity == identity;
    });
    if (found == root_.children.end()) {
      return false;
    }
    open(*found);
    return true;
  }

  Outcome key(Key key, int64_t now) {
    now_ = now;
    switch (key) {
    case Key::kUp:
    case Key::kDown:
      return move(key == Key::kUp ? -1 : 1);
    case Key::kHome:
    case Key::kEnd:
      if (rows_.empty()) {
        return {};
      }
      return key == Key::kHome ? selectIndex(0) : move(-1, rows_.size());
    case Key::kEnter:
      return choose(selected_, now);
    case Key::kRight:
      // Only with nothing typed, when the field has no caret to move.
      if (query_.empty() && selected_ < rows_.size() && rows_[selected_].kind == Row::Kind::kMenu) {
        return open(*rows_[selected_].item);
      }
      return {};
    case Key::kLeft:
    case Key::kBackspace:
      // Likewise, the field's when something is typed.
      return query_.empty() ? up() : Outcome{};
    case Key::kBack: {
      // Up a level whatever is typed, which it clears, since the search was begun from the menu
      // being left. Nothing at the top.
      if (path_.empty()) {
        return {};
      }
      query_.clear();
      auto outcome = up();
      outcome.query = std::string();
      return outcome;
    }
    case Key::kEscape:
      // Clears what is typed, staying in the open menu; with nothing typed, closes from any level.
      if (!query_.empty()) {
        type("", now);
        return {.changed = true, .query = std::string()};
      }
      return {.close = true};
    case Key::kPin:
    case Key::kForget: {
      const auto *item = selected_ < rows_.size() ? rows_[selected_].item : nullptr;
      const auto &then = !item              ? std::function<void()>()
                         : key == Key::kPin ? item->pin
                                            : item->forget;
      if (!then) {
        return {};
      }
      return {.changed = true, .then = then};
    }
    }
    return {};
  }

  // A row chosen, by Enter or a click.
  Outcome choose(size_t index, int64_t now) {
    now_ = now;
    if (index >= rows_.size()) {
      return {};
    }
    const auto &row = rows_[index];
    switch (row.kind) {
    case Row::Kind::kSeparator:
      return {};
    case Row::Kind::kMenu:
      if (recorded(*row.item)) {
        history_.record(row.identity, now);
      }
      return open(*row.item);
    case Row::Kind::kAction:
      if (!row.enabled) {
        return {};
      }
      // Typing found it, so a stray Enter after one letter must not stop the machine.
      if (row.destructive && !query_.empty() && confirming_ != row.identity) {
        confirming_ = row.identity;
        selected_ = index;
        return {.changed = true};
      }
      if (recorded(*row.item)) {
        history_.record(row.identity, now);
      }
      return {.close = true, .action = row.item};
    case Row::Kind::kCommand:
      if (row.command.empty()) {
        return {};
      }
      history_.record(row.identity, now);
      return {.close = true, .command = row.command};
    }
    return {};
  }

  // Selects a row, as the pointer moving over it does. A separator cannot be selected.
  Outcome selectIndex(size_t index) {
    if (index >= rows_.size() || index == selected_ || rows_[index].kind == Row::Kind::kSeparator) {
      return {};
    }
    selected_ = index;
    confirming_.clear();
    return {.changed = true};
  }

private:
  // Moves the selection a row up or down, wrapping, over the separators, from `from`, or from the
  // selection.
  Outcome move(int by, std::optional<size_t> from = std::nullopt) {
    if (rows_.empty()) {
      return {};
    }
    auto count = static_cast<int64_t>(rows_.size());
    auto next = static_cast<int64_t>(from.value_or(selected_));
    for (int64_t step = 0; step < count; ++step) {
      next = (next + by + count) % count;
      if (rows_[static_cast<size_t>(next)].kind != Row::Kind::kSeparator) {
        break;
      }
    }
    return selectIndex(static_cast<size_t>(next));
  }

  Outcome open(const Item &menu) {
    path_.push_back(&menu);
    query_.clear();
    confirming_.clear();
    refresh();
    selected_ = 0;
    return {.changed = true, .query = std::string()};
  }

  Outcome up() {
    if (path_.empty()) {
      return {};
    }
    auto left = path_.back()->identity;
    path_.pop_back();
    confirming_.clear();
    refresh();
    selected_ = 0;
    select(left);
    return {.changed = true};
  }

  std::string selectedIdentity() const {
    return selected_ < rows_.size() ? rows_[selected_].identity : std::string();
  }

  void select(const std::string &identity) {
    auto found = std::ranges::find_if(
        rows_, [&](const Row &row) { return !identity.empty() && row.identity == identity; });
    selected_ = found == rows_.end() ? 0 : static_cast<size_t>(found - rows_.begin());
  }

  // Selects the row at `index`, or the last before it that can be selected.
  void settle(size_t index) {
    selected_ = rows_.empty() ? 0 : std::min(index, rows_.size() - 1);
    while (selected_ > 0 && rows_[selected_].kind == Row::Kind::kSeparator) {
      --selected_;
    }
  }

  static Row rowOf(const Item &item, std::string path) {
    return {.kind = item.kind == Item::Kind::kMenu        ? Row::Kind::kMenu
                    : item.kind == Item::Kind::kSeparator ? Row::Kind::kSeparator
                                                          : Row::Kind::kAction,
            .name = item.name,
            .path = std::move(path),
            .identity = item.identity,
            .shortcut = item.shortcut,
            .destructive = item.destructive,
            .enabled = item.enabled,
            .checked = item.checked,
            .radio = item.radio,
            .item = &item};
  }

  void refresh() {
    rows_.clear();
    if (query_.empty()) {
      // A separator only between two other rows, and never two together.
      const auto &menu = path_.empty() ? root_ : *path_.back();
      bool separated = false;
      for (const auto &child : menu.children) {
        if (child.kind == Item::Kind::kSeparator) {
          separated = !rows_.empty();
          continue;
        }
        if (separated) {
          rows_.push_back(rowOf(Item::separator(), {}));
          rows_.back().item = nullptr;
          separated = false;
        }
        rows_.push_back(rowOf(child, {}));
      }
      return;
    }

    struct Found {
      Row row;
      Tier tier;
      double weight;
      bool application;
    };
    std::vector<Found> found;
    auto query = std::string_view(query_);
    while (!query.empty() && query.front() == ' ') {
      query.remove_prefix(1);
    }
    while (!query.empty() && query.back() == ' ') {
      query.remove_suffix(1);
    }
    if (query.empty()) {
      return;
    }

    auto visit = [&](auto &&self, const Item &menu, const std::string &path) -> void {
      for (const auto &child : menu.children) {
        if (child.kind == Item::Kind::kSeparator) {
          continue;
        }
        auto tier = match(child.name, child.keywords, query);
        if (tier != Tier::kNone) {
          found.push_back(
              {rowOf(child, path), tier, history_.weight(child.identity, now_), child.application});
        }
        if (child.kind == Item::Kind::kMenu && child.searched) {
          self(self, child, path.empty() ? child.name : path + " › " + child.name);
        }
      }
    };
    // Within an open menu kept out of search from elsewhere, it alone, in its own order.
    const Item *within = nullptr;
    for (const auto *menu : path_) {
      within = menu->searched ? within : menu;
    }
    if (within) {
      visit(visit, *within, within->name);
    } else {
      visit(visit, root_, {});
    }

    // Commands run before, found by their text.
    bool remembered = false;
    for (const auto &[identity, use] : history_.uses()) {
      if (!commands_ || !identity.starts_with(kCommandPrefix)) {
        continue;
      }
      auto text = identity.substr(kCommandPrefix.size());
      auto tier = match(text, {}, query);
      if (tier == Tier::kNone) {
        continue;
      }
      remembered |= tier == Tier::kWhole;
      found.push_back({{.kind = Row::Kind::kCommand,
                        .name = text,
                        .path = "Run",
                        .identity = identity,
                        .command = splitCommand(text)},
                       tier,
                       History::weightOf(use, now_),
                       false});
    }

    std::ranges::stable_sort(found, [&](const Found &left, const Found &right) {
      if (left.tier != right.tier) {
        return left.tier < right.tier;
      }
      if (within) {
        return false;
      }
      if (left.row.enabled != right.row.enabled) {
        return left.row.enabled;
      }
      if (left.weight != right.weight) {
        return left.weight > right.weight;
      }
      if (left.application != right.application) {
        return left.application;
      }
      auto compared = std::lexicographical_compare_three_way(
          left.row.name.begin(), left.row.name.end(), right.row.name.begin(), right.row.name.end(),
          [](char a, char b) { return fold(a) <=> fold(b); });
      return compared < 0;
    });

    // The Run row: last, or first when the text starts with an installed program's name and nothing
    // matches as well as a whole name does. A remembered command with the same text stands for it.
    std::optional<Row> run;
    auto words = splitCommand(query);
    if (commands_ && !remembered && !words.empty()) {
      run = Row{.kind = Row::Kind::kCommand,
                .name = "Run \"" + std::string(query) + "\"",
                .path = {},
                .identity = std::string(kCommandPrefix) + std::string(query),
                .command = std::move(words)};
    }
    auto promoted =
        run && installed_ && installed_(run->command.front()) &&
        std::ranges::none_of(found, [](const Found &each) { return each.tier == Tier::kWhole; });
    if (promoted) {
      rows_.push_back(std::move(*run));
    }
    for (auto &each : found) {
      rows_.push_back(std::move(each.row));
    }
    if (run && !promoted) {
      rows_.push_back(std::move(*run));
    }
  }

  // Whether choosing `item` counts toward history: it does not when it, or a menu open around it,
  // says not.
  bool recorded(const Item &item) const {
    return item.recorded &&
           std::ranges::all_of(path_, [](const Item *menu) { return menu->recorded; });
  }

  Item root_;
  std::vector<const Item *> path_;
  std::string query_;
  std::vector<Row> rows_;
  size_t selected_ = 0;
  std::string confirming_;
  int64_t now_ = 0;
  History history_;
  bool commands_ = false;
  std::function<bool(std::string_view)> installed_;
};

} // namespace desktop::ui::launcher

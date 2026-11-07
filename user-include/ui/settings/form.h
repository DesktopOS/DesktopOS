#pragma once
#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <settings/path.h>
#include <settings/registry.h>
#include <string>
#include <ui/controls.h>
#include <ui/files/browser.h>
#include <ui/settings/text.h>
#include <vector>

namespace desktop::settings {

// A settings form, generated from the schemas of a registry's domains: the system's in the Settings
// window, or an application's own in its settings window.
//
// With more than one domain, a drop-down list at the top chooses one, and the form shows that
// domain's settings. Edits in a domain are kept while another is shown, and Apply writes every
// domain's edits. The drop-down also lists the window's own pages (Page), after the domains.
//
// One control per leaf key, chosen by the schema: a boolean is a checkbox, a property with an
// `enum` is a column of radio buttons captioned by its `x-ui-enum-titles`, or a drop-down of them
// with `x-ui-control: "dropdown"`, a string with `format: "color"` is a color picker,
// bounded numbers annotated with `x-ui-control: "slider"` are horizontal sliders with a readout,
// and anything else is a text field. Each setting has its label -- the title, range and unit the
// schema declares -- in a column the form's labels share,
// and its control beside it. Objects become headed groups, and arrays of booleans become groups of
// checkboxes. A map -- an object whose members the schema does not name, only their shape, by
// `additionalProperties` -- is a list of named entries to choose, add and remove, with the chosen
// entry's settings below it. Adding a schema property is enough to add a setting here; this file
// names none.
//
// Slider steps come from `x-ui-step` (one by default); `x-ui-unit` is shown in the label. A string
// with `x-ui-keys-of` naming a map in the same domain is a drop-down of that map's entries, and one
// with `x-ui-control: "zone"` is a time zone: a drop-down of regions and one of the chosen region's
// places, from zoneTable. One with `x-ui-control: "file"` is a path: a text field with Browse
// beside it, which asks `browse` to choose a file of the kinds `x-ui-file-types` lists. A key under
// `"readOnly": true` is shown as its label and value rather than a control.
class Form {
public:
  // What one control edits. Text or a flag holds the preview; sliders mirror the numeric text.
  // `type` converts it back to a Value of the right kind on apply.
  struct Map;

  struct Field {
    std::string key;    // fully qualified, and the control's identity
    std::string title;  // the caption, with range and unit already in it
    std::string type;   // the schema's type name, or "map" for a map's place in the form
    std::string domain; // the domain the key is in
    const Value *node = nullptr;
    Map *map = nullptr;              // the map a "map" field stands for
    std::vector<Value> choices;      // non-empty when the schema declares an enum
    std::vector<std::string> titles; // the choices as shown: x-ui-enum-titles, or their spellings
    size_t element = 0;              // index within an array-valued key
    bool array = false;
    bool readOnly = false; // shown, but never collected: the store would refuse it

    ui::State<std::string> content{std::string()};
    ui::State<bool> flag{false};
    // A slider's float binding mirrors content on declaration; gestures write back to content.
    // Keeping the stored spelling preserves values between steps until the user moves the slider.
    ui::State<float> number{0};
    // A drop-down of choices' title, as it shows it; content is the choice.
    ui::State<std::string> shown{std::string()};
    // A zone picker's region and place, as its drop-downs show them; content is the zone's name.
    ui::State<std::string> region{std::string()};
    ui::State<std::string> place{std::string()};

    // The store's value when this control last loaded from it, in the control's format. A control
    // that differs from it has been edited, and only edited controls are written back.
    std::string loaded;
    bool loadedFlag = false;
    // Set when the store's value changed during an edit. The edit is kept, and the caption shows
    // the new value while they differ.
    bool external = false;
  };

  // One entry of a map, and the controls of its settings. Edits to the list are kept here until
  // Apply, like edits to a control.
  struct Entry {
    std::string name;
    bool added = false;   // made in this form, and not in the store
    bool removed = false; // to be removed from the store
    bool reset = false;   // to be put back to what the layers below the user's give it
    std::vector<std::unique_ptr<Field>> fields;
  };

  struct Map {
    std::string key; // fully qualified
    std::string title;
    std::string domain;
    const Value *node = nullptr;  // the map's schema
    const Value *entry = nullptr; // each entry's: its additionalProperties
    std::vector<std::unique_ptr<Entry>> entries;
    ui::State<std::string> selected{std::string()}; // the entry shown
    ui::State<std::string> name{std::string()};     // the name of one to add
  };

  // A page of the window's own in place of a domain's settings, such as the Settings window's
  // Privacy page. The drop-down lists pages after the domains. A page acts as it is used, so the
  // footer shows only its own status line with one, not Apply, Restore defaults or the form's
  // status.
  struct Page {
    std::string name;    // as select names it, such as "privacy"
    std::string heading; // as the drop-down shows it
    std::function<ui::Element()> view;
    // Runs each time the page is chosen, as by select or the drop-down, to bring it up to date.
    std::function<void()> shown;
    // What the footer's status line says, or nothing.
    std::function<std::string()> status;
  };
  std::vector<Page> pages;

  ui::Lifetime lifetime;
  bool busy = false;
  std::string status = "Preview preferences; changes stay in this window.";
  std::function<void()> save;

  // Chooses a file for a path field (`x-ui-control: "file"`), offering the kinds of file its schema
  // lists: the window opens a file dialog, which writes the path chosen into the field's content.
  // Unset, as on the build machine, the field's Browse button is disabled.
  std::function<void(Field &field, std::vector<ui::files::Filter> types)> browse;

  // The time zone database's table of zones, which a zone picker lists: tab-separated lines whose
  // third column names a zone. See services/time.md.
  std::string zoneTable = "/Desktop/Data/Zoneinfo/zone1970.tab";

  // Builds the controls from every domain's schema and fills them with current values. Domains are
  // ordered with `system` first, then the rest, each alphabetically. The window's registry holds
  // only the system's domains (see main.cpp), but the order holds for any registry it is given.
  void build(const Registry &registry) {
    fields_.clear();
    groups_.clear();
    maps_.clear();
    auto names = registry.domains();
    std::sort(names.begin(), names.end(), [](const std::string &left, const std::string &right) {
      const bool leftSystem = left.rfind("system.", 0) == 0;
      const bool rightSystem = right.rfind("system.", 0) == 0;
      return leftSystem == rightSystem ? left < right : leftSystem;
    });

    for (const auto &name : names) {
      const auto *store = registry.domain(name);
      if (store == nullptr) {
        continue;
      }
      groups_.push_back({name, heading(name, store->schema().document()), fields_.size(), 0});
      domain_ = name;
      addObject(store->schema().document(), name, store->schema().readOnly({}));
      groups_.back().count = fields_.size() - groups_.back().first;
    }
    // Keep showing the same domain or page across a rebuild, or the first if it has gone.
    if (!shownGroup() && !shownPage() && !groups_.empty()) {
      shown_.set(groups_.front().heading);
    }
    load(registry);
  }

  // Shows a domain's settings or a page, by its name; a name with neither leaves the form as it is.
  void select(std::string_view name) {
    for (const auto &group : groups_) {
      if (group.name == name) {
        shown_.set(group.heading);
        return;
      }
    }
    for (const auto &page : pages) {
      if (page.name == name) {
        shown_.set(page.heading);
        chosen();
        return;
      }
    }
  }

  // The name of the domain or page shown, or empty when there are none.
  std::string selected() const {
    if (const auto *page = shownPage()) {
      return page->name;
    }
    const auto *group = shownGroup();
    return group ? group->name : std::string();
  }

  // Fills every control from the registry's current values, discarding edits, maps' included.
  void load(const Registry &registry) {
    for (auto &owned : fields_) {
      if (owned->type != "map") {
        loadField(*owned, registry);
      }
    }
    for (auto &map : maps_) {
      loadMap(*map, registry);
    }
  }

  // Loads one domain's current values after its store changed. Unedited controls show the new
  // value. Edited controls keep their edit: the new value becomes the comparison baseline, and the
  // caption shows it until they agree or the edit is applied. Read-only keys have no edits to keep.
  // False if no control's value changed.
  bool refresh(const Registry &registry, std::string_view domain) {
    bool changed = false, kept = false;
    for (const auto &group : groups_) {
      if (group.name != domain) {
        continue;
      }
      for (size_t index = group.first; index < group.first + group.count; ++index) {
        refreshField(*fields_[index], registry, changed, kept);
      }
    }
    // A map nobody is editing is read again whole, since entries may have come or gone. One being
    // edited keeps its entries, and its controls are refreshed as any other's are.
    for (auto &map : maps_) {
      if (map->domain != domain) {
        continue;
      }
      if (!pending(*map)) {
        changed = loadMap(*map, registry) || changed;
        continue;
      }
      for (auto &entry : map->entries) {
        for (auto &field : entry->fields) {
          refreshField(*field, registry, changed, kept);
        }
      }
    }
    if (kept) {
      status = "Changed elsewhere while being edited here; Apply keeps the edits.";
    } else if (changed) {
      status = "Updated with a change made elsewhere.";
    }
    return changed;
  }

  // Resets the shown domain's controls to their schema defaults, without writing anything. Other
  // domains are left as they are, since their settings are not on screen.
  void restoreDefaults() {
    const auto *group = shownGroup();
    if (!group) {
      return;
    }
    for (size_t index = group->first; index < group->first + group->count; ++index) {
      auto &field = *fields_[index];
      if (field.map) {
        restoreMap(*field.map);
        continue;
      }
      const auto *node = field.node;
      if (const auto *fallback = element(field, node ? node->find("default") : nullptr)) {
        set(field, *fallback);
      }
    }
    status = "Preview defaults restored for " + group->heading + ".";
  }

  // Writes edited controls back, one domain at a time. A domain is the unit of a file and of
  // validation, so each is updated atomically and saved separately; the first that fails validation
  // stops the rest, and those already written stay written. Unedited keys are not written, so
  // values saved by another writer are preserved. An array is written whole when any element was
  // edited.
  //
  // A map's entries are put back first, then removed, then its controls are written with the rest,
  // so an entry restored to its defaults and then edited keeps the edit.
  bool apply(Registry &registry, Diagnostic &error) {
    for (const auto &group : groups_) {
      Changes changes;
      if (!collect(group, changes, error)) {
        return false;
      }
      if (changes.empty()) {
        continue;
      }
      auto *store = registry.domain(group.name);
      if (store == nullptr) {
        error = {group.name, "is not an installed settings domain"};
        return false;
      }
      // A store uses paths within its domain, so the domain name is stripped on the way in and
      // added back to any key it reports, so failures name the full key the user typed.
      auto relative = [&group](const std::string &key) {
        return key.substr(group.name.size() + 1);
      };
      bool written = true;
      for (const auto &key : changes.resets) {
        written = written && store->reset(relative(key), error);
      }
      for (const auto &key : changes.removals) {
        written = written && store->remove(relative(key), error);
      }
      for (auto &update : changes.updates) {
        update.path = relative(update.path);
      }
      if (!written || (!changes.updates.empty() && !store->setMany(changes.updates, error)) ||
          !store->save(error)) {
        error.path = error.path.empty() ? group.name : group.name + "." + error.path;
        return false;
      }
      // Reloaded from the store, so an edit typed as "1.50" shows as the saved "1.5".
      for (size_t index = group.first; index < group.first + group.count; ++index) {
        auto &field = *fields_[index];
        if (field.map) {
          loadMap(*field.map, registry);
        } else {
          loadField(field, registry);
        }
      }
    }
    return true;
  }

  // Adds an entry to a map, with its settings at the entry schema's defaults, and shows it.
  // Refused, with the reason in the status line, for a name that is empty or already an entry's.
  bool addEntry(Map &map, std::string name) {
    if (name.empty()) {
      status = "Type a name for the new entry first.";
      return false;
    }
    if (visible(map, name)) {
      status = name + " is already in " + map.title + ".";
      return false;
    }
    // One removed here and added back is the one that was there.
    if (auto *removed = find(map, name)) {
      removed->removed = false;
    } else {
      auto entry = makeEntry(map, name);
      entry->added = true;
      for (auto &field : entry->fields) {
        if (const auto *fallback =
                element(*field, field->node ? field->node->find("default") : nullptr)) {
          take(*field, *fallback);
          set(*field, *fallback);
        }
      }
      map.entries.push_back(std::move(entry));
    }
    map.selected.set(name);
    map.name.set(std::string());
    status = "Added " + name + "; not yet applied.";
    return true;
  }

  // Removes an entry from a map, shipped or not; Restore defaults brings back the shipped ones.
  bool removeEntry(Map &map, const std::string &name) {
    auto *entry = find(map, name);
    if (!entry || entry->removed) {
      return false;
    }
    // Marked rather than erased, even when added here, since a control's action may still refer to
    // its fields until the form is drawn again. An added entry marked removed writes nothing.
    entry->removed = true;
    const auto names = entryNames(map);
    map.selected.set(names.empty() ? std::string() : names.front());
    status = "Removed " + name + "; not yet applied.";
    return true;
  }

  // The map editing a key, for tests and for the controls that name one.
  Map *mapAt(std::string_view key) {
    for (auto &map : maps_) {
      if (map->key == key) {
        return map.get();
      }
    }
    return nullptr;
  }

  // The entries a map shows, in order: those not removed.
  static std::vector<std::string> entryNames(const Map &map) {
    std::vector<std::string> names;
    for (const auto &entry : map.entries) {
      if (!entry->removed) {
        names.push_back(entry->name);
      }
    }
    return names;
  }

  bool empty() const { return fields_.empty(); }

  // The control editing a key, for tests that need to type into one; a map entry's included.
  Field *field(std::string_view key) {
    for (auto &candidate : fields_) {
      if (candidate->key == key && !candidate->array && !candidate->map) {
        return candidate.get();
      }
    }
    for (auto &map : maps_) {
      for (auto &entry : map->entries) {
        for (auto &candidate : entry->fields) {
          if (candidate->key == key && !candidate->array) {
            return candidate.get();
          }
        }
      }
    }
    return nullptr;
  }

  ui::Element view() {
    using namespace ui;
    std::vector<Element> header;
    std::vector<Element> body;
    if (groups_.empty()) {
      header.push_back(label("empty", "No settings schemas are installed."));
    } else if (groups_.size() + pages.size() > 1) {
      std::vector<std::string> headings;
      for (const auto &group : groups_) {
        headings.push_back(group.heading);
      }
      for (const auto &page : pages) {
        headings.push_back(page.heading);
      }
      header.push_back(
          grid("domain-grid", {labelled("domain-row", label("domain-label", "Settings for"),
                                        {comboBox("domain", std::move(headings), shown_.bind(),
                                                  {lifetime.token(), [this] { chosen(); }})})}));
    }
    if (const auto *page = shownPage()) {
      auto shown = scroll("page", {page->view()});
      shown.height = fill();
      header.push_back(std::move(shown));
      header.push_back(column("footer", {label("status", page->status ? page->status() : "")}));
      return column("window", std::move(header), {.gap = 8});
    }
    if (const auto *shown = shownGroup()) {
      const auto &group = *shown;
      for (size_t index = group.first; index < group.first + group.count;) {
        // An array's elements go in their own scroll region so a long array does not push the rest
        // of the form out of the window.
        if (fields_[index]->array) {
          const auto key = fields_[index]->key;
          std::vector<Element> items;
          while (index < group.first + group.count && fields_[index]->array &&
                 fields_[index]->key == key) {
            control(*fields_[index], items);
            ++index;
          }
          body.push_back(scroll(key + "-items", {grid(key + "-grid", std::move(items))}, 160));
          continue;
        }
        control(*fields_[index], body);
        ++index;
      }
    }
    // Apply is the default, so Enter in a field applies the form. While an edit has no value, the
    // status line names it in place of the form's status, since it may be in another domain.
    const auto needed = busy ? std::string() : missing();
    auto apply = defaultButton("apply", busy ? "Applying..." : "Apply",
                               {lifetime.token(),
                                [this] {
                                  if (save) {
                                    save();
                                  }
                                }},
                               !busy && needed.empty());
    auto reset = button("reset", "Restore defaults",
                        {lifetime.token(), [this] { restoreDefaults(); }}, !busy);
    // The fields' labels share one column, so their controls line up.
    auto settings = scroll("settings", {grid("fields", std::move(body))});
    settings.height = fill();
    header.push_back(std::move(settings));
    auto help = paragraph(
        "help", "Tab / Shift+Tab: focus. Space: toggle/select. Arrows: choose, edit or scroll.",
        LabelStyle::Secondary);
    header.push_back(column(
        "footer", {row("actions", {std::move(reset), spacer("action-space"), std::move(apply)}),
                   label("status", needed.empty() ? status : needed), std::move(help)}));
    return column("window", std::move(header), {.gap = 8});
  }

private:
  struct Group {
    std::string name; // the domain these fields belong to
    std::string heading;
    size_t first = 0;
    size_t count = 0;
  };

  // The group the drop-down names, or null.
  const Group *shownGroup() const {
    for (const auto &group : groups_) {
      if (group.heading == shown_.get()) {
        return &group;
      }
    }
    return nullptr;
  }

  // The page the drop-down names, or null.
  const Page *shownPage() const {
    for (const auto &page : pages) {
      if (page.heading == shown_.get()) {
        return &page;
      }
    }
    return nullptr;
  }

  // A domain or page was chosen: a page is brought up to date.
  void chosen() {
    if (const auto *page = shownPage(); page && page->shown) {
      page->shown();
    }
  }

  // What Apply writes to one domain: entries put back, entries removed, and values set.
  struct Changes {
    std::vector<std::string> resets;
    std::vector<std::string> removals;
    std::vector<SettingUpdate> updates;
    bool empty() const { return resets.empty() && removals.empty() && updates.empty(); }
  };

  // Fields are constructed in place, since ui::State can be neither copied nor moved. They go to
  // the form, or to the map entry being built.
  Field &add(std::string key, std::string title, std::string type, const Value &node) {
    target_->push_back(std::make_unique<Field>());
    auto &field = *target_->back();
    field.key = std::move(key);
    field.title = std::move(title);
    field.type = std::move(type);
    field.domain = domain_;
    field.node = &node;
    return field;
  }

  void loadField(Field &field, const Registry &registry) {
    if (const auto *value = element(field, registry.get(field.key))) {
      take(field, *value);
      set(field, *value);
    }
    field.external = false;
  }

  // See refresh().
  void refreshField(Field &field, const Registry &registry, bool &changed, bool &kept) {
    const auto *value =
        (field.type == "object" || field.map) ? nullptr : element(field, registry.get(field.key));
    const bool editing = !field.readOnly && edited(field);
    if (value == nullptr || !take(field, *value)) {
      return;
    }
    changed = true;
    if (!editing) {
      set(field, *value);
      return;
    }
    field.external = true;
    kept = true;
  }

  // Builds a map's entries from the store's, discarding edits to them, and keeps the shown entry
  // if it is still there. False if the entries and their values are what they were.
  bool loadMap(Map &map, const Registry &registry) {
    std::vector<std::pair<std::string, std::string>> before;
    for (const auto &entry : map.entries) {
      for (const auto &field : entry->fields) {
        before.emplace_back(field->key, field->loaded);
      }
      before.emplace_back(entry->name, std::string());
    }
    map.entries.clear();
    if (const auto *value = registry.get(map.key); value && value->isObject()) {
      for (const auto &[name, member] : value->asObject()) {
        auto entry = makeEntry(map, name);
        for (auto &field : entry->fields) {
          loadField(*field, registry);
        }
        map.entries.push_back(std::move(entry));
      }
    }
    const auto names = entryNames(map);
    if (std::find(names.begin(), names.end(), map.selected.get()) == names.end()) {
      map.selected.set(names.empty() ? std::string() : names.front());
    }
    std::vector<std::pair<std::string, std::string>> after;
    for (const auto &entry : map.entries) {
      for (const auto &field : entry->fields) {
        after.emplace_back(field->key, field->loaded);
      }
      after.emplace_back(entry->name, std::string());
    }
    return before != after;
  }

  // An entry's controls, from the map's entry schema. A map inside an entry is not edited here.
  std::unique_ptr<Entry> makeEntry(Map &map, const std::string &name) {
    auto entry = std::make_unique<Entry>();
    entry->name = name;
    auto *form = target_;
    auto domain = std::move(domain_);
    target_ = &entry->fields;
    domain_ = map.domain;
    inEntry_ = true;
    addObject(*map.entry, path::join(map.key, name), false);
    inEntry_ = false;
    target_ = form;
    domain_ = std::move(domain);
    return entry;
  }

  static Entry *find(Map &map, std::string_view name) {
    for (auto &entry : map.entries) {
      if (entry->name == name) {
        return entry.get();
      }
    }
    return nullptr;
  }

  static bool visible(Map &map, std::string_view name) {
    const auto *entry = find(map, name);
    return entry && !entry->removed;
  }

  // Whether a map holds edits Apply would write.
  static bool pending(const Map &map) {
    for (const auto &entry : map.entries) {
      if (entry->added || entry->removed || entry->reset) {
        return true;
      }
      for (const auto &field : entry->fields) {
        if (!field->readOnly && field->type != "object" && edited(*field)) {
          return true;
        }
      }
    }
    return false;
  }

  // Puts a map back to the entries its schema ships, with their shipped settings: others go, and a
  // shipped entry removed earlier comes back. Nothing is written until Apply, which puts each
  // shipped entry back to the layers below the user's.
  void restoreMap(Map &map) {
    const auto *shipped = map.node->find("default");
    for (auto &entry : map.entries) {
      const auto *value = (shipped && shipped->isObject()) ? shipped->find(entry->name) : nullptr;
      if (!value) {
        entry->removed = true;
        continue;
      }
      entry->removed = false;
      entry->reset = !entry->added;
      restoreEntry(map, *entry, *value);
    }
    if (shipped && shipped->isObject()) {
      for (const auto &[name, value] : shipped->asObject()) {
        if (find(map, name)) {
          continue;
        }
        auto entry = makeEntry(map, name);
        entry->reset = true;
        restoreEntry(map, *entry, value);
        map.entries.push_back(std::move(entry));
      }
    }
    const auto names = entryNames(map);
    if (std::find(names.begin(), names.end(), map.selected.get()) == names.end()) {
      map.selected.set(names.empty() ? std::string() : names.front());
    }
  }

  // Shows a shipped entry's settings: what the shipped value says, else each setting's default.
  // They count as unedited, since putting the entry back writes them.
  static void restoreEntry(const Map &map, Entry &entry, const Value &shipped) {
    const auto entryKey = path::join(map.key, entry.name);
    for (auto &field : entry.fields) {
      const Value *value = nullptr;
      if (field->key.size() > entryKey.size() + 1) {
        value = element(*field,
                        shipped.atPath(std::string_view(field->key).substr(entryKey.size() + 1)));
      }
      if (!value) {
        value = element(*field, field->node ? field->node->find("default") : nullptr);
      }
      if (value) {
        take(*field, *value);
        set(*field, *value);
      }
      field->external = false;
    }
  }

  // A domain's heading: its path with the last component replaced by the schema's title, as in
  // "System / Display" or "Apps / Settings".
  static std::string heading(const std::string &name, const Value &document) {
    auto path = domain::pathFor(name);
    const auto last = path.rfind('/');
    const auto *title = document.find("title");
    if (title != nullptr && title->isString()) {
      path.replace(last == std::string::npos ? 0 : last + 1, std::string::npos, title->asString());
    }
    std::string readable;
    for (char character : path) {
      if (character == '/') {
        readable += " / ";
        continue;
      }
      readable.push_back(character);
    }
    return readable;
  }

  static std::string typeOf(const Value &node) {
    const auto *type = node.find("type");
    return type && type->isString() ? type->asString() : std::string();
  }

  // A control's caption: the schema's title, then any range and unit it declares, so the user knows
  // the limits before entering a value.
  static std::string caption(const Value &node, const std::string &fallback) {
    const auto *title = node.find("title");
    std::string result = title && title->isString() ? title->asString() : fallback;
    const auto *minimum = node.find("minimum");
    const auto *maximum = node.find("maximum");
    if (minimum != nullptr && maximum != nullptr) {
      result += " (" + text::format(*minimum) + "-" + text::format(*maximum);
      if (const auto *unit = node.find("x-ui-unit"); unit && unit->isString()) {
        result += " " + unit->asString();
      }
      result += ")";
    } else if (const auto *unit = node.find("x-ui-unit"); unit && unit->isString()) {
      result += " (" + unit->asString() + ")";
    }
    return result;
  }

  static bool marked(const Value &node) {
    const auto *flag = node.find("readOnly");
    return flag && flag->isBoolean() && flag->asBoolean();
  }

  void addObject(const Value &node, const std::string &prefix, bool readOnly) {
    const auto *properties = node.find("properties");
    if (properties == nullptr || !properties->isObject()) {
      return;
    }
    for (const auto &entry : properties->asObject()) {
      addProperty(entry.second, path::join(prefix, entry.first), entry.first,
                  readOnly || marked(entry.second));
    }
  }

  // An object the schema gives no members of its own, only the shape of every member.
  static bool isMap(const Value &node) {
    const auto *additional = node.find("additionalProperties");
    const auto *properties = node.find("properties");
    return additional && additional->isObject() &&
           (!properties || !properties->isObject() || properties->asObject().empty());
  }

  void addProperty(const Value &node, const std::string &key, const std::string &name,
                   bool readOnly) {
    const auto type = typeOf(node);
    if (type == "object" && isMap(node)) {
      // A map in a map's entry, and a read-only one, are left to the file and the command line.
      if (inEntry_ || readOnly) {
        return;
      }
      auto map = std::make_unique<Map>();
      map->key = key;
      map->title = caption(node, name);
      map->domain = domain_;
      map->node = &node;
      map->entry = node.find("additionalProperties");
      add(key, map->title, "map", node).map = map.get();
      maps_.push_back(std::move(map));
      return;
    }
    if (type == "object") {
      add(key, caption(node, name), "object", node);
      addObject(node, key, readOnly);
      return;
    }
    if (type == "array") {
      addArray(node, key, name, readOnly);
      return;
    }

    auto &field = add(key, caption(node, name), type, node);
    field.readOnly = readOnly;
    if (const auto *choices = node.find("enum"); choices && choices->isArray()) {
      field.choices = choices->asArray();
      const auto *titles = node.find("x-ui-enum-titles");
      for (size_t i = 0; i < field.choices.size(); ++i) {
        const Value *title = titles && titles->isArray() && i < titles->asArray().size()
                                 ? &titles->asArray()[i]
                                 : nullptr;
        field.titles.push_back(title && title->isString() ? title->asString()
                                                          : text::format(field.choices[i]));
      }
    }
  }

  // An array becomes one control per element; a schema-driven form cannot go further without a way
  // to add and remove rows. Its length is whatever the schema fixes, so variable-length arrays are
  // edited in the file or from the command line.
  void addArray(const Value &node, const std::string &key, const std::string &name, bool readOnly) {
    const auto *items = node.find("items");
    const auto *minimum = node.find("minItems");
    const auto *maximum = node.find("maxItems");
    if (items == nullptr || minimum == nullptr || maximum == nullptr || !minimum->isInteger() ||
        !maximum->isInteger() || minimum->asInteger() != maximum->asInteger() ||
        minimum->asInteger() <= 0) {
      return;
    }
    add(key, caption(node, name), "object", node);
    const auto type = typeOf(*items);
    for (int64_t index = 0; index < minimum->asInteger(); ++index) {
      auto &element = add(key, "Item " + std::to_string(index + 1), type, node);
      element.element = static_cast<size_t>(index);
      element.array = true;
      element.readOnly = readOnly;
    }
  }

  // The part of a key's value one control shows: the value, or one array element.
  static const Value *element(const Field &field, const Value *value) {
    if (value == nullptr || !field.array) {
      return value;
    }
    return value->isArray() && field.element < value->asArray().size()
               ? &value->asArray()[field.element]
               : nullptr;
  }

  // Records a value as the store's current value. False if it already was.
  static bool take(Field &field, const Value &value) {
    const bool flag = field.type == "boolean" && value.isBoolean() && value.asBoolean();
    auto text = field.type == "boolean" ? std::string() : text::format(value);
    if (text == field.loaded && flag == field.loadedFlag) {
      return false;
    }
    field.loaded = std::move(text);
    field.loadedFlag = flag;
    return true;
  }

  static bool edited(const Field &field) {
    return field.type == "boolean" ? field.flag.get() != field.loadedFlag
                                   : field.content.get() != field.loaded;
  }

  // The caption, showing the stored value when it changed during an edit that still differs.
  static std::string title(const Field &field) {
    if (!field.external || !edited(field)) {
      return field.title;
    }
    const auto stored =
        field.type == "boolean" ? std::string(field.loadedFlag ? "on" : "off") : field.loaded;
    return field.title + " [changed elsewhere to " + stored + "]";
  }

  static void set(Field &field, const Value &value) {
    if (field.type == "boolean") {
      field.flag.set(value.isBoolean() && value.asBoolean());
      return;
    }
    field.content.set(text::format(value));
  }

  // What keeps Apply disabled: the first edit, in any domain and not only the one shown, that Apply
  // would write without a value, named by where it is; nothing when every edit has one. A field
  // Apply leaves alone may be empty: an optional key the store does not hold, such as a plumbing
  // rule's file when the rule makes a URL.
  std::string missing() const {
    auto filled = [](const std::vector<std::unique_ptr<Field>> &fields, const Field &field) {
      return field.type == "object" || field.type == "boolean" || field.map || field.readOnly ||
             !field.content.get().empty() || emptyAllowed(field) ||
             !written(fields, 0, fields.size(), field);
    };
    // The domain's heading, then an array element's array, as their headings show them.
    auto place = [this](const Field &field) {
      for (const auto &group : groups_) {
        if (group.name == field.domain) {
          return group.heading + " / ";
        }
      }
      return std::string();
    };
    auto titled = [](const std::vector<std::unique_ptr<Field>> &fields, const Field &field) {
      if (field.array) {
        for (const auto &other : fields) {
          if (other->key == field.key && !other->array) {
            return other->title + " / " + field.title;
          }
        }
      }
      return field.title;
    };
    for (const auto &field : fields_) {
      if (!filled(fields_, *field)) {
        return "Apply needs a value for " + place(*field) + titled(fields_, *field) + ".";
      }
    }
    for (const auto &map : maps_) {
      for (const auto &entry : map->entries) {
        for (const auto &field : entry->fields) {
          if (!entry->removed && !filled(entry->fields, *field)) {
            return "Apply needs a value for " + place(*field) + map->title + " / " + entry->name +
                   " / " + titled(entry->fields, *field) + ".";
          }
        }
      }
    }
    return {};
  }

  // Whether an empty field is a value: a plain string the schema lets be empty, such as a path
  // left unset. Every other type has no empty spelling.
  static bool emptyAllowed(const Field &field) {
    if (field.type != "string" || !field.node || field.node->find("format")) {
      return false;
    }
    const auto *minimum = field.node->find("minLength");
    return !minimum || (minimum->isInteger() && minimum->asInteger() == 0);
  }

  bool collect(const Group &group, Changes &changes, Diagnostic &error) const {
    for (size_t index = group.first; index < group.first + group.count; ++index) {
      const auto &field = *fields_[index];
      if (field.map) {
        if (!collectMap(*field.map, changes, error)) {
          return false;
        }
        continue;
      }
      if (!collectField(fields_, group.first, group.count, field, changes.updates, error)) {
        return false;
      }
    }
    return true;
  }

  // An entry added here is written as an empty object, which takes its entry schema's defaults,
  // then with any of its settings edited since.
  static bool collectMap(const Map &map, Changes &changes, Diagnostic &error) {
    for (const auto &entry : map.entries) {
      const auto key = path::join(map.key, entry->name);
      if (entry->removed) {
        if (!entry->added) {
          changes.removals.push_back(key);
        }
        continue;
      }
      if (entry->reset) {
        changes.resets.push_back(key);
      }
      if (entry->added) {
        changes.updates.push_back({key, Value(Value::Object{})});
      }
      for (const auto &field : entry->fields) {
        if (!collectField(entry->fields, 0, entry->fields.size(), *field, changes.updates, error)) {
          return false;
        }
      }
    }
    return true;
  }

  // One control's edit, if it has one. An array's elements are among `fields[first, first+count)`,
  // and the array is written whole when any element was edited.
  static bool collectField(const std::vector<std::unique_ptr<Field>> &fields, size_t first,
                           size_t count, const Field &field, std::vector<SettingUpdate> &updates,
                           Diagnostic &error) {
    if (field.type == "object" || field.readOnly || !written(fields, first, count, field)) {
      return true;
    }
    if (field.array) {
      if (updates.empty() || updates.back().path != field.key) {
        updates.push_back({field.key, Value(Value::Array{})});
      }
      Value element;
      if (!value(field, element, error)) {
        return false;
      }
      updates.back().value.asArray().push_back(std::move(element));
      return true;
    }
    Value single;
    if (!value(field, single, error)) {
      return false;
    }
    updates.push_back({field.key, std::move(single)});
    return true;
  }

  static bool written(const std::vector<std::unique_ptr<Field>> &fields, size_t first, size_t count,
                      const Field &field) {
    if (!field.array) {
      return edited(field);
    }
    for (size_t index = first; index < first + count; ++index) {
      const auto &other = *fields[index];
      if (other.array && other.key == field.key && edited(other)) {
        return true;
      }
    }
    return false;
  }

  static bool value(const Field &field, Value &into, Diagnostic &error) {
    if (field.type == "boolean") {
      into = Value(field.flag.get());
      return true;
    }
    if (text::parse(field.content.get(), field.type, into)) {
      return true;
    }
    error = {field.key, "is not a " + (field.type.empty() ? std::string("value") : field.type)};
    return false;
  }

  struct SliderRange {
    double minimum, maximum, step;
  };

  // Unsupported or incomplete slider annotations leave the ordinary numeric text field.
  static std::optional<SliderRange> sliderRange(const Field &field, const Value *schema) {
    if (!schema || (field.type != "number" && field.type != "integer")) {
      return {};
    }
    const auto *control = schema->find("x-ui-control");
    const auto *minimum = schema->find("minimum");
    const auto *maximum = schema->find("maximum");
    const auto *step = schema->find("x-ui-step");
    if (!control || !control->isString() || control->asString() != "slider" || !minimum ||
        !minimum->isNumber() || !maximum || !maximum->isNumber() || (step && !step->isNumber())) {
      return {};
    }
    SliderRange range{minimum->asNumber(), maximum->asNumber(), step ? step->asNumber() : 1};
    float low = range.minimum, high = range.maximum, increment = range.step;
    if (!std::isfinite(low) || !std::isfinite(high) || !std::isfinite(high - low) ||
        !std::isfinite(increment) || low >= high || increment <= 0 || low + increment == low ||
        high - increment == high) {
      return {};
    }
    // Every integer in this range is representable by the toolkit's float binding.
    if (field.type == "integer" &&
        (std::abs(range.minimum) > 16777216 || std::abs(range.maximum) > 16777216 ||
         std::floor(range.minimum) != range.minimum || std::floor(range.maximum) != range.maximum ||
         std::floor(range.step) != range.step)) {
      return {};
    }
    return range;
  }

  static void slide(Field &field, SliderRange range) {
    auto current = field.number.get();
    double number;
    if (current <= static_cast<float>(range.minimum)) {
      number = range.minimum;
    } else if (current >= static_cast<float>(range.maximum)) {
      number = range.maximum;
    } else {
      // Float controls have seven significant decimal digits. Round the stepped value to that
      // precision so fractional steps do not expose binary float noise in the readout or file.
      number = range.minimum + std::round((current - range.minimum) / range.step) * range.step;
      if (field.type == "number") {
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), "%.7g", number);
        number = std::strtod(buffer, nullptr);
      }
      number = std::clamp(number, range.minimum, range.maximum);
    }
    field.content.set(text::format(field.type == "integer" ? Value(static_cast<int64_t>(number))
                                                           : Value(number)));
  }

  void control(Field &field, std::vector<ui::Element> &into) {
    using namespace ui;
    if (field.map) {
      mapControl(*field.map, into);
      return;
    }
    if (field.type == "object") {
      auto heading = label(field.key, field.title, LabelStyle::Heading);
      heading.height = 26;
      into.push_back(std::move(heading));
      return;
    }
    // Each setting is one line: its label in the column the form's labels share, then its control.
    const auto id = field.key + suffix(field);
    if (field.readOnly) {
      const auto shown = field.type == "boolean" ? std::string(field.flag.get() ? "true" : "false")
                                                 : field.content.get();
      into.push_back(
          labelled(id, label(id + "-label", field.title), {label(id + "-value", shown)}));
      return;
    }
    // A check box carries its own title after the box, as in Windows, so its label column is empty
    // and the box lines up with the other controls.
    if (field.type == "boolean") {
      into.push_back(labelled(id + "-row", label(id + "-label", ""),
                              {checkbox(id, title(field), field.flag.bind(),
                                        {lifetime.token(), [this] {
                                           status = "Preview updated; not yet applied.";
                                         }})}));
      return;
    }
    if (!field.choices.empty()) {
      if (const auto *kind = field.node ? field.node->find("x-ui-control") : nullptr;
          kind && kind->isString() && kind->asString() == "dropdown") {
        dropdownControl(field, id, into);
        return;
      }
      std::vector<Element> choices;
      for (size_t i = 0; i < field.choices.size(); ++i) {
        auto spelling = text::format(field.choices[i]);
        choices.push_back(radioButton(
            id + "-" + spelling, field.titles[i], spelling, field.content.bind(),
            {lifetime.token(), [this] { status = "Preview updated; not yet applied."; }}));
      }
      into.push_back(labelled(id + "-choices", label(id + "-name", title(field)),
                              {column(id + "-options", std::move(choices))}, {.alignTop = true}));
      return;
    }
    const auto *schema = field.array && field.node ? field.node->find("items") : field.node;
    if (const auto *kind = schema ? schema->find("x-ui-control") : nullptr;
        kind && kind->isString() && kind->asString() == "zone" && field.type == "string") {
      zoneControl(field, id, into);
      return;
    }
    if (const auto *kind = schema ? schema->find("x-ui-control") : nullptr;
        kind && kind->isString() && kind->asString() == "file" && field.type == "string") {
      fileControl(field, id, *schema, into);
      return;
    }
    if (const auto *keys = schema ? schema->find("x-ui-keys-of") : nullptr;
        keys && keys->isString() && field.type == "string") {
      if (auto *map = mapAt(path::join(field.domain, keys->asString()))) {
        auto names = entryNames(*map);
        // A name no entry has is still shown, as what the setting says.
        if (!field.content.get().empty() &&
            std::find(names.begin(), names.end(), field.content.get()) == names.end()) {
          names.push_back(field.content.get());
        }
        into.push_back(labelled(id + "-row", label(id + "-label", title(field)),
                                {comboBox(id, std::move(names), field.content.bind(),
                                          {lifetime.token(), [this] {
                                             status = "Preview updated; not yet applied.";
                                           }})}));
        return;
      }
    }
    if (auto range = sliderRange(field, schema)) {
      Value number;
      if (text::parse(field.content.get(), field.type, number) && number.isNumber()) {
        field.number.set(static_cast<float>(number.asNumber()));
      }
      auto track = slider(id, title(field), field.number.bind(), range->minimum, range->maximum,
                          range->step, std::min(range->maximum - range->minimum, 10 * range->step),
                          {lifetime.token(), [this, &field, range = *range] {
                             slide(field, range);
                             status = "Preview updated; not yet applied.";
                           }});
      auto readout = label(id + "-value", field.content.get());
      readout.width = 64;
      into.push_back(labelled(id + "-row", label(id + "-label", title(field)),
                              {std::move(track), std::move(readout)}));
      return;
    }
    const auto *format = schema ? schema->find("format") : nullptr;
    if (field.type == "string" && format && format->isString() && format->asString() == "color") {
      into.push_back(labelled(id + "-row", label(id + "-label", title(field)),
                              {colorPicker(id, title(field), field.content.bind(),
                                           {lifetime.token(), [this] {
                                              status = "Preview updated; not yet applied.";
                                            }})}));
      return;
    }
    into.push_back(labelled(id + "-row", label(id + "-label", title(field)), {field_(field)}));
  }

  // An enum as a drop-down of its titles, for a list too long for radio buttons. A value the enum
  // does not list, which the store would refuse, is shown as it is spelled.
  void dropdownControl(Field &field, const std::string &id, std::vector<ui::Element> &into) {
    using namespace ui;
    auto titles = field.titles;
    std::string current = field.content.get();
    for (size_t i = 0; i < field.choices.size(); ++i) {
      if (text::format(field.choices[i]) == field.content.get()) {
        current = field.titles[i];
      }
    }
    if (std::find(titles.begin(), titles.end(), current) == titles.end()) {
      titles.push_back(current);
    }
    field.shown.set(current);
    into.push_back(labelled(id + "-row", label(id + "-label", title(field)),
                            {comboBox(id, std::move(titles), field.shown.bind(),
                                      {lifetime.token(), [this, &field] {
                                         for (size_t i = 0; i < field.titles.size(); ++i) {
                                           if (field.titles[i] == field.shown.get()) {
                                             field.content.set(text::format(field.choices[i]));
                                           }
                                         }
                                         status = "Preview updated; not yet applied.";
                                       }})}));
  }

  // The zones zoneTable lists, by region and sorted: America to New_York,
  // Argentina/Buenos_Aires and the rest. Read once; a missing table lists none.
  const std::map<std::string, std::vector<std::string>> &zones() {
    if (!zonesRead_) {
      zonesRead_ = true;
      std::ifstream table(zoneTable);
      std::string line;
      while (std::getline(table, line)) {
        if (line.empty() || line.front() == '#') {
          continue;
        }
        auto first = line.find('\t');
        auto second = first == std::string::npos ? first : line.find('\t', first + 1);
        if (second == std::string::npos) {
          continue;
        }
        auto end = line.find('\t', second + 1);
        auto name = line.substr(second + 1, end == std::string::npos ? end : end - second - 1);
        if (auto slash = name.find('/'); slash != std::string::npos) {
          zones_[name.substr(0, slash)].push_back(name.substr(slash + 1));
        }
      }
      for (auto &[region, places] : zones_) {
        std::sort(places.begin(), places.end());
      }
    }
    return zones_;
  }

  // A zone's name as a person reads it, with spaces for underscores, and back. Zone names have no
  // spaces of their own.
  static std::string spaced(std::string name) {
    std::replace(name.begin(), name.end(), '_', ' ');
    return name;
  }
  static std::string unspaced(std::string name) {
    std::replace(name.begin(), name.end(), ' ', '_');
    return name;
  }

  // A time zone as two drop-downs: its region, UTC first, and the region's places. Choosing a
  // region chooses its first place. A zone the table does not list, such as US/Eastern, is still
  // shown, as what the setting says.
  void zoneControl(Field &field, const std::string &id, std::vector<ui::Element> &into) {
    using namespace ui;
    const auto &table = zones();
    const auto &value = field.content.get();
    auto slash = value.find('/');
    auto region = value.substr(0, slash);
    auto place = slash == std::string::npos ? std::string() : spaced(value.substr(slash + 1));

    std::vector<std::string> regions{"UTC"};
    for (const auto &entry : table) {
      regions.push_back(entry.first);
    }
    if (!region.empty() && std::find(regions.begin(), regions.end(), region) == regions.end()) {
      regions.push_back(region);
    }
    std::vector<std::string> places;
    if (auto found = table.find(region); found != table.end()) {
      for (const auto &name : found->second) {
        places.push_back(spaced(name));
      }
    }
    if (!place.empty() && std::find(places.begin(), places.end(), place) == places.end()) {
      places.push_back(place);
    }
    field.region.set(region);
    field.place.set(place);

    std::vector<Element> controls;
    controls.push_back(comboBox(id + "-region", std::move(regions), field.region.bind(),
                                {lifetime.token(), [this, &field] {
                                   auto chosen = field.region.get();
                                   const auto &table = zones();
                                   auto found = table.find(chosen);
                                   field.content.set(found == table.end() || found->second.empty()
                                                         ? chosen
                                                         : chosen + "/" + found->second.front());
                                   status = "Preview updated; not yet applied.";
                                 }}));
    if (!places.empty()) {
      controls.push_back(comboBox(id + "-place", std::move(places), field.place.bind(),
                                  {lifetime.token(), [this, &field] {
                                     field.content.set(field.region.get() + "/" +
                                                       unspaced(field.place.get()));
                                     status = "Preview updated; not yet applied.";
                                   }}));
    }
    into.push_back(labelled(id + "-row", label(id + "-label", title(field)), std::move(controls)));
  }

  // A path to a file as its text field and Browse beside it, which asks `browse` for a file of the
  // kinds `x-ui-file-types` lists: objects with a `name` and lower-case `extensions`.
  void fileControl(Field &field, const std::string &id, const Value &schema,
                   std::vector<ui::Element> &into) {
    using namespace ui;
    std::vector<files::Filter> types;
    if (const auto *listed = schema.find("x-ui-file-types"); listed && listed->isArray()) {
      for (const auto &type : listed->asArray()) {
        const auto *name = type.isObject() ? type.find("name") : nullptr;
        const auto *extensions = type.isObject() ? type.find("extensions") : nullptr;
        if (!name || !name->isString() || !extensions || !extensions->isArray()) {
          continue;
        }
        files::Filter filter{name->asString(), {}};
        for (const auto &extension : extensions->asArray()) {
          if (extension.isString()) {
            filter.extensions.push_back(extension.asString());
          }
        }
        types.push_back(std::move(filter));
      }
    }
    auto chooser = button(id + "-browse", "Browse...",
                          {lifetime.token(),
                           [this, &field, types] {
                             if (browse) {
                               browse(field, types);
                             }
                           }},
                          bool(browse) && !busy);
    into.push_back(labelled(id + "-row", label(id + "-label", title(field)),
                            {field_(field), std::move(chooser)}));
  }

  // A map as a heading, then its entries to choose from with Remove beside them, a name to add one
  // by, and the chosen entry's settings.
  void mapControl(Map &map, std::vector<ui::Element> &into) {
    using namespace ui;
    auto heading = label(map.key, map.title, LabelStyle::Heading);
    heading.height = 26;
    into.push_back(std::move(heading));
    auto names = entryNames(map);
    if (names.empty()) {
      into.push_back(labelled(map.key + "-entries-row",
                              label(map.key + "-entries-label", "Entries"),
                              {label(map.key + "-none", "None")}));
    } else {
      into.push_back(labelled(
          map.key + "-entries-row", label(map.key + "-entries-label", "Entry"),
          {comboBox(map.key + "-entries", std::move(names), map.selected.bind()),
           button(map.key + "-remove", "Remove",
                  {lifetime.token(), [this, &map] { removeEntry(map, map.selected.get()); }},
                  !busy)}));
    }
    into.push_back(labelled(
        map.key + "-add-row", label(map.key + "-add-label", "New entry"),
        {ui::field(map.key + "-name", "", map.name.bind(), {.compact = true}),
         button(map.key + "-add", "Add",
                {lifetime.token(), [this, &map] { addEntry(map, map.name.get()); }}, !busy)}));
    if (auto *entry = find(map, map.selected.get()); entry && !entry->removed) {
      for (auto &field : entry->fields) {
        control(*field, into);
      }
    }
  }

  static std::string suffix(const Field &field) {
    return field.array ? "-" + std::to_string(field.element) : std::string();
  }

  // A field without its own caption, since its label is beside it: compact, with no hint.
  static ui::Element field_(Field &item) {
    ui::FieldOptions options{.compact = true};
    const auto *schema = item.array && item.node ? item.node->find("items") : item.node;
    const auto *maximum = schema ? schema->find("maxLength") : nullptr;
    if (maximum && maximum->isInteger() && maximum->asInteger() >= 0) {
      options.maxLength = std::min(options.maxLength, static_cast<size_t>(maximum->asInteger()));
    }
    return ui::field(item.key + suffix(item), "", item.content.bind(), options);
  }

  // Held by pointer since ui::State can be neither copied nor moved, and a field's address must
  // survive the vector growing while the form is built.
  std::vector<std::unique_ptr<Field>> fields_;
  std::vector<Group> groups_;
  std::vector<std::unique_ptr<Map>> maps_;

  // Where add() puts fields, and the domain they are in, while the form or an entry is built.
  std::vector<std::unique_ptr<Field>> *target_ = &fields_;
  std::string domain_;
  bool inEntry_ = false;

  // The heading of the domain shown, which the drop-down binds to.
  ui::State<std::string> shown_{std::string()};

  // zoneTable's zones, once read.
  bool zonesRead_ = false;
  std::map<std::string, std::vector<std::string>> zones_;
};

} // namespace desktop::settings

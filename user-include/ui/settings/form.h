#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <set>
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
// With more than one domain, a list down the window's left side chooses one, and the form shows
// that domain's settings beside it. The list also names the window's own pages (Page). Each edit
// is saved once it is complete, as its control says (Saving): a choice as it is made, a slider once
// it stops moving and typing once it is finished.
//
// One control per leaf key, chosen by the schema, as apps/settings/README.md tabulates. Each
// setting has its label in a column every domain's labels share, and its control beside it. Objects
// become headed groups. A map -- an object whose members the schema does not name, only their
// shape, by `additionalProperties` -- is a list of named entries to choose, add and remove, with
// the chosen entry's settings below it, and so is an array of objects with `x-ui-entry-title`.
// The groups and maps at a domain's top level, and the runs of settings between them, are the
// sections a wide window lays side by side (ui::flow). Adding a schema property is enough to add a
// setting here; this file names none.
class Form {
public:
  // What one control edits. Text or a flag holds the edit; sliders mirror the numeric text.
  // `type` converts it back to a Value of the right kind as it is saved.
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
    bool hidden = false;   // loaded and written, but no control is shown for it
    std::string range;     // the limits for its tooltip, where its caption has no room for them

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
    // A list editor's selected row and the item being typed; content is the whole list.
    ui::State<std::optional<size_t>> row{std::nullopt};
    ui::State<std::string> item{std::string()};

    // The store's value when this control last loaded from it, in the control's format. A control
    // that differs from it has been edited, and only edited controls are written back.
    std::string loaded;
    bool loadedFlag = false;
    // Its content when its control last said the edit was complete: a choice made, a slider moved
    // or typing finished. Typed since, it is not written until typing is finished (ready).
    std::string entered;
    // Set when the store's value changed during an edit. The edit is kept, and the caption shows
    // the new value while they differ.
    bool external = false;
  };

  // One entry of a map, and the controls of its settings. Edits to the list are kept here until
  // they are saved, like edits to a control.
  struct Entry {
    std::string name;
    std::string key; // its settings' prefix: the map's key and its name, or its place in an array
    Value stored;    // what an array element holds, members with no control included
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
    const Value *entry = nullptr; // each entry's: its additionalProperties or items
    std::string noun = "entry";   // what its controls call an entry: x-ui-entry-noun
    // An array of objects has no names of its own: an entry is named by this member of it, which
    // is written with the entry and has no control. Empty for a map.
    std::string titleKey;
    // Each key is an application, listed by the name people know it by (x-ui-entry-names). Programs
    // add these, so there is no control for that.
    bool applications = false;
    size_t added = 0; // how many entries have been made, so each has its own key
    std::vector<std::unique_ptr<Entry>> entries;
    ui::State<std::string> selected{std::string()}; // the entry shown
    ui::State<std::string> shown{std::string()};    // the same, as an application is listed
    ui::State<std::string> name{std::string()};     // the name of one to add
    // The entry the setting naming one of them (x-ui-keys-of) named when it was last shown; see
    // follow().
    std::string followed;
  };

  // A page of the window's own in place of a domain's settings, such as the Settings window's
  // Privacy page. The list of pages names them among the system's domains. A page acts as it is
  // used, as the form does, but has no Restore defaults, and the status bar shows its own status
  // rather than the form's.
  struct Page {
    std::string name;    // as select names it, such as "privacy"
    std::string heading; // as the list of pages shows it
    // A domain the page stands in for, if any: the list does not name the domain, and selecting it
    // selects the page, as the Display page does for system.display.
    std::string replaces;
    // Its sections, which flow down columns side by side as the form's do in a wide window.
    std::function<std::vector<ui::Element>()> view;
    // Runs each time the page is chosen, as by select or the list, to bring it up to date.
    std::function<void()> shown;
    // What the status bar says, or nothing.
    std::function<std::string()> status;
  };
  std::vector<Page> pages;

  ui::Lifetime lifetime;
  std::string status;

  // When an edit is saved: at once, as a check box's is, or once its control settles, as a slider's
  // is when it stops moving, so that a run of changes is written once.
  enum class Saving : uint8_t { Now, Settled };
  // Asks for the edits to be saved (apply). Unset, as in the host test, nothing is asked.
  std::function<void(Saving)> save;

  // How wide the settings and the buttons below them are, scroll bar included, when an
  // application's settings window opens. They grow and shrink with the window after that.
  static constexpr float kWidth = 480;
  // How narrow a column of settings can be. A window wide enough for two or more of these, when one
  // column would scroll, flows the page's sections down columns side by side (ui::flow).
  static constexpr float kColumn = 440;
  // How wide a slider, or a field naming a map's new entry, grows: what is chosen along one or
  // typed in the other needs no more, and a wide column would otherwise stretch it across. A field
  // that can hold a long value, such as a path, grows with the column.
  static constexpr float kControl = 320;

  // Chooses a file for a path field (`x-ui-control: "file"`), offering the kinds of file its schema
  // lists: the window opens a file dialog, which writes the path chosen into the field's content.
  // Unset, as on the build machine, the field's Browse button is disabled.
  std::function<void(Field &field, std::vector<ui::files::Filter> types)> browse;

  // The installed font families, for a font setting (`x-ui-control: "font"`), or only those with
  // fixed-pitch faces. Unset, as on the build machine, the setting is a text field.
  std::function<std::vector<std::string>(bool fixedPitch)> fontFamilies;

  // A choice of the installed applications (`x-ui-control: "application"`), each as people see it
  // and as a setting names it. Asked once, when the form is built; unset, the setting is a text
  // field.
  struct Choice {
    std::string title;
    std::string value;
  };
  std::function<std::vector<Choice>()> applications;

  // The name people know an application by, as a setting names it, or nothing for one that is not
  // installed: how a map of them (`x-ui-entry-names: "applications"`) lists its entries. Unset,
  // they are listed by their keys.
  std::function<std::string(const std::string &)> applicationName;

  // The time zone database's table of zones, which a zone picker lists: tab-separated lines whose
  // third column names a zone. See services/time.md.
  std::string zoneTable = "/Desktop/Data/Zoneinfo/zone1970.tab";

  // Builds the controls from every domain's schema and fills them with current values.
  void build(const Registry &registry) {
    const auto keep = selected();
    fields_.clear();
    groups_.clear();
    maps_.clear();
    struct Named {
      std::string name, title;
      const Store *store;
    };
    std::vector<Named> named;
    for (const auto &name : registry.domains()) {
      if (const auto *store = registry.domain(name)) {
        named.push_back({name, pageTitle(name, store->schema().document()), store});
      }
    }
    for (const auto &[name, title, store] : named) {
      groups_.push_back(
          {name, heading(name, store->schema().document()), title, fields_.size(), 0});
      domain_ = name;
      addObject(store->schema().document(), name, store->schema().readOnly({}));
      groups_.back().count = fields_.size() - groups_.back().first;
    }
    // Keep showing the same domain or page across a rebuild, or the first if it has gone.
    shown_.set(indexOf(keep));
    if (!shown_.get() && !groups_.empty()) {
      shown_.set(size_t(0));
    }
    load(registry);
  }

  // Shows a domain's settings or a page, by its name; a name with neither leaves the form as it is.
  void select(std::string_view name) {
    if (auto index = indexOf(name)) {
      shown_.set(index);
      chosen();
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
      follow(*map);
    }
  }

  // Loads one domain's current values after its store changed. Unedited controls show the new
  // value. Edited controls keep their edit: the new value becomes the comparison baseline, and the
  // caption shows it until they agree or the edit is saved. Read-only keys have no edits to keep.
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
      } else {
        for (auto &entry : map->entries) {
          for (auto &field : entry->fields) {
            refreshField(*field, registry, changed, kept);
          }
        }
      }
      follow(*map);
    }
    if (kept) {
      status = "Changed elsewhere during this edit. Finishing the edit overwrites that change.";
    } else if (changed) {
      status = "Updated with a change made elsewhere.";
    }
    return changed;
  }

  // Resets the shown domain's controls to their schema defaults, and saves them. Other domains are
  // left as they are, since their settings are not on screen.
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
      } else if (unsettable(field)) {
        clear(field);
      }
    }
    for (auto &map : maps_) {
      follow(*map);
    }
    status = "Restored the defaults of " + group->heading + ".";
    request(Saving::Now);
  }

  // Writes the edits that are complete, one domain at a time: with `finished`, as the window saves
  // them, those whose control said they are (ready), and otherwise every edit, as closing the
  // window does. A domain is the unit of a file and of validation, so its edits are set together
  // and saved, or where the store refuses them together, one at a time, so that one it refuses does
  // not keep the rest from being saved. An edit not complete, without a value yet or refused stays
  // in its control to be finished or corrected, and the rest are loaded again from the store, so an
  // edit typed as "1.50" shows as the saved "1.5". Unedited keys are not written, so values saved
  // by another writer are kept. An array is written whole when any element was edited. False, with
  // `error` naming the first edit refused, if any was.
  //
  // A map's entries are put back first, then removed, then its controls are written with the rest,
  // so an entry restored to its defaults and then edited keeps the edit.
  bool apply(Registry &registry, Diagnostic &error, bool finished = false) {
    Outcome outcome;
    for (const auto &group : groups_) {
      Changes changes;
      collect(group, changes, finished, outcome);
      if (changes.empty()) {
        continue;
      }
      auto *store = registry.domain(group.name);
      if (store == nullptr) {
        outcome.refuse({group.name, "is not an installed settings domain"});
        continue;
      }
      // A store uses paths within its domain, so the domain name is stripped on the way in and
      // added back to any key it reports, so failures name the full key the user typed.
      auto relative = [&group](const std::string &key) {
        return key.substr(group.name.size() + 1);
      };
      auto refuse = [&](const std::string &key, Diagnostic why) {
        why.path = why.path.empty() ? group.name : group.name + "." + why.path;
        outcome.refuse(std::move(why));
        changes.held.insert(key);
      };
      for (const auto &key : changes.resets) {
        if (Diagnostic why; !store->reset(relative(key), why)) {
          refuse(key, std::move(why));
        }
      }
      for (const auto &key : changes.removals) {
        if (Diagnostic why; !store->remove(relative(key), why)) {
          refuse(key, std::move(why));
        }
      }
      auto updates = changes.updates;
      for (auto &update : updates) {
        update.path = relative(update.path);
      }
      if (Diagnostic together; !updates.empty() && !store->setMany(updates, together)) {
        for (size_t index = 0; index < updates.size(); ++index) {
          if (Diagnostic why; !store->set(updates[index].path, updates[index].value, why)) {
            refuse(changes.updates[index].path, std::move(why));
          }
        }
      }
      // Nothing of the domain reached its file, so every edit stays to be saved again.
      if (Diagnostic why; !store->save(why)) {
        why.path = why.path.empty() ? group.name : group.name + "." + why.path;
        outcome.refuse(std::move(why));
        continue;
      }
      for (size_t index = group.first; index < group.first + group.count; ++index) {
        auto &field = *fields_[index];
        if (field.map) {
          const auto &key = field.map->key;
          if (std::ranges::none_of(changes.held, [&](const std::string &held) {
                return held == key || held.starts_with(key + ".");
              })) {
            loadMap(*field.map, registry);
          }
        } else if (!changes.held.contains(field.key)) {
          loadField(field, registry);
        }
      }
    }
    if (outcome.refused) {
      error = outcome.error;
    }
    return !outcome.refused;
  }

  // Adds an entry to a map, with its settings at the entry schema's defaults, and shows it.
  // Refused, with the reason in the status bar, for a name that is empty or already an entry's.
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
        // Written with the entry, as it is what names it.
        if (!map.titleKey.empty() && field->key == path::join(entry->key, map.titleKey)) {
          field->content.set(name);
          field->entered = name;
        }
      }
      map.entries.push_back(std::move(entry));
    }
    map.selected.set(name);
    map.name.set(std::string());
    status = "Added " + name + ".";
    request(Saving::Now);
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
    status = "Removed " + name + ".";
    request(Saving::Now);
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

  // The list of pages, if there is more than one, beside what the one chosen shows, then the status
  // bar along the window's bottom edge. Its window host has no padding, so that the bar spans the
  // window, and the rest keeps an 8-unit margin.
  ui::Element view() {
    using namespace ui;
    const auto rows = order();
    auto shown = pane();
    shown.width = fill();
    shown.height = fill();
    auto main = std::move(shown);
    if (rows.size() > 1) {
      std::vector<std::string> titles;
      for (auto index : rows) {
        titles.push_back(index < groups_.size() ? groups_[index].title
                                                : pages[index - groups_.size()].heading);
      }
      auto chooser = listBox("pages", std::move(titles), shown_.bind(),
                             {lifetime.token(), [this] { chosen(); }});
      chooser.height = fill();
      main = row("main", {std::move(chooser), std::move(main)}, {.gap = 8});
      main.height = fill();
    }
    auto body = column("body", {std::move(main)}, {.inset = 8});
    body.height = fill();
    // While an edit has no value, the status bar names it in place of the form's status, since it
    // may be in another domain.
    std::string said;
    if (const auto *page = shownPage()) {
      said = page->status ? page->status() : std::string();
    } else {
      const auto needed = missing();
      said = needed.empty() ? status : needed;
    }
    return column("window", {std::move(body), statusBar("status-bar", {label("status", said)})},
                  {.gap = 0});
  }

private:
  struct Group {
    std::string name;    // the domain these fields belong to
    std::string heading; // the status bar's name for it, with where it is
    std::string title;   // the list of pages' name for it
    size_t first = 0;
    size_t count = 0;
  };

  // The list's rows, top to bottom, each a domain's group or, past the groups, a page: the system's
  // domains and the window's own pages, then the rest, each alphabetically by the name the list
  // shows. The window's registry holds only the system's domains (see main.cpp), but the order
  // holds for any registry it is given.
  std::vector<size_t> order() const {
    std::vector<size_t> rows(groups_.size() + pages.size());
    std::iota(rows.begin(), rows.end(), size_t(0));
    auto title = [this](size_t index) -> const std::string & {
      return index < groups_.size() ? groups_[index].title : pages[index - groups_.size()].heading;
    };
    auto system = [this](size_t index) {
      return index >= groups_.size() || groups_[index].name.rfind("system.", 0) == 0;
    };
    std::stable_sort(rows.begin(), rows.end(), [&](size_t left, size_t right) {
      return system(left) == system(right) ? title(left) < title(right) : system(left);
    });
    std::erase_if(rows, [this](size_t index) {
      return index < groups_.size() &&
             std::ranges::any_of(
                 pages, [&](const Page &page) { return page.replaces == groups_[index].name; });
    });
    return rows;
  }

  // The list's row for a domain or page, by its name; a domain a page stands in for is the page's.
  std::optional<size_t> indexOf(std::string_view name) const {
    for (const auto &page : pages) {
      if (!page.replaces.empty() && page.replaces == name) {
        name = page.name;
      }
    }
    const auto rows = order();
    for (size_t row = 0; row < rows.size(); ++row) {
      const auto index = rows[row];
      if ((index < groups_.size() ? groups_[index].name : pages[index - groups_.size()].name) ==
          name) {
        return row;
      }
    }
    return std::nullopt;
  }

  // The group or page the list has selected, as an index into the groups and then the pages.
  std::optional<size_t> shownIndex() const {
    const auto row = shown_.get();
    if (!row) {
      return std::nullopt;
    }
    const auto rows = order();
    return *row < rows.size() ? std::optional(rows[*row]) : std::nullopt;
  }

  // The group the list has selected, or null.
  const Group *shownGroup() const {
    const auto index = shownIndex();
    return index && *index < groups_.size() ? &groups_[*index] : nullptr;
  }

  // The page the list has selected, or null.
  const Page *shownPage() const {
    const auto index = shownIndex();
    return index && *index >= groups_.size() ? &pages[*index - groups_.size()] : nullptr;
  }

  // What is shown beside the list of pages, or as the whole window with no list: the settings or
  // page, then, for settings, an etched line and their buttons. A page or domain's content is keyed
  // by its name, so each keeps its own scroll position and a new one starts at its top.
  ui::Element pane() {
    using namespace ui;
    std::vector<Element> contents;
    if (groups_.empty() && pages.empty()) {
      contents.push_back(label("empty", "No settings schemas are installed."));
    }
    if (const auto *page = shownPage()) {
      auto shown = flow("page", page->view(), kColumn, 0, {.gap = 12});
      shown.height = fill();
      auto keyed = column(page->name, {std::move(shown)});
      keyed.height = fill();
      contents.push_back(std::move(keyed));
      return column("pane", std::move(contents), {.gap = 8});
    }
    // Every page's captions share one column, so a control starts in the same place on each, and
    // in each of a page's columns.
    const auto shared = captions();
    // The page's sections, each a grid of its rows, which a wide window lays side by side: each
    // group and map at the domain's top level, and each run of the settings between them.
    std::vector<Element> sections;
    std::vector<Element> body;
    std::string section;
    auto close = [&] {
      if (!body.empty()) {
        sections.push_back(grid(section, std::move(body), {}, shared));
        body.clear();
      }
    };
    if (const auto *shown = shownGroup()) {
      const auto &group = *shown;
      bool grouped = false; // whether the section open is a group or map
      for (size_t index = group.first; index < group.first + group.count;) {
        const auto &field = *fields_[index];
        const bool top = field.key.find('.', field.domain.size() + 1) == std::string::npos;
        const bool heads = field.type == "object" || field.map;
        if (!field.hidden && top && (heads || grouped)) {
          close();
          section = identity(field) + "-section";
          grouped = heads;
        } else if (section.empty()) {
          section = identity(field) + "-section";
        }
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
          body.push_back(
              scroll(key + "-items", {grid(key + "-grid", std::move(items), {}, shared)}, 160));
          continue;
        }
        control(*fields_[index], body);
        ++index;
      }
    }
    close();
    auto settings = flow("settings", std::move(sections), kColumn);
    settings.height = fill();
    const auto *group = shownGroup();
    auto keyed = column(group ? group->name : std::string("none"), {std::move(settings)});
    keyed.height = fill();
    contents.push_back(std::move(keyed));
    // Restore defaults saves at once, as every edit does, and can take away what a person added,
    // such as a color scheme, so it asks first, in place.
    std::vector<Element> actions;
    if (group && (confirming_ == group->name)) {
      // The question takes the row's room, so it is not clipped short of it.
      auto question = label("reset-question", "Restore every setting here to its default?");
      question.width = fill();
      actions = {
          std::move(question),
          button("reset-cancel", "Cancel", {lifetime.token(), [this] { confirming_.clear(); }}),
          button("reset-confirm", "Restore", {lifetime.token(), [this] {
                                                confirming_.clear();
                                                restoreDefaults();
                                              }})};
    } else {
      actions = {button("reset", "Restore defaults",
                        {lifetime.token(),
                         [this] {
                           if (const auto *shown = shownGroup()) {
                             confirming_ = shown->name;
                           }
                         }},
                        group != nullptr),
                 spacer("action-space")};
    }
    contents.push_back(
        column("footer", {etchedLine("edge"), row("actions", std::move(actions))}, {.gap = 8}));
    return column("pane", std::move(contents), {.gap = 8});
  }

  // What the first column of each domain's grid holds, every domain's and every map entry's, as
  // controlRows captions them: a check box that can be changed and a heading have none.
  std::vector<std::string> captions() {
    std::vector<std::string> result;
    auto add = [&](auto &&self, const Field &field) -> void {
      if (field.hidden || field.type == "object" || (field.type == "boolean" && !field.readOnly)) {
        return;
      }
      if (!field.map) {
        result.push_back(title(field));
        return;
      }
      auto named = field.map->noun;
      named[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(named[0])));
      result.push_back(std::move(named));
      if (!field.map->applications) {
        result.push_back("New " + field.map->noun);
      }
      for (const auto &entry : field.map->entries) {
        for (const auto &each : entry->fields) {
          self(self, *each);
        }
      }
    };
    for (const auto &field : fields_) {
      add(add, *field);
    }
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
  }

  // A domain or page was chosen: a page is brought up to date.
  void chosen() {
    if (const auto *page = shownPage(); page && page->shown) {
      page->shown();
    }
  }

  // What saving writes to one domain: entries put back, entries removed and values set, and the
  // keys of the edits it leaves in their controls, not yet complete or refused.
  struct Changes {
    std::vector<std::string> resets;
    std::vector<std::string> removals;
    std::vector<SettingUpdate> updates;
    std::set<std::string> held;
    bool empty() const { return resets.empty() && removals.empty() && updates.empty(); }
  };

  // The first edit a save refused, if any.
  struct Outcome {
    Diagnostic error;
    bool refused = false;
    void refuse(Diagnostic why) {
      if (!refused) {
        error = std::move(why);
        refused = true;
      }
    }
  };

  // Asks for the edits to be saved, if anything is listening.
  void request(Saving when) {
    if (save) {
      save(when);
    }
  }

  // An edit its control says is complete, saved at once or once it settles.
  void changed(Field &field, Saving when) {
    field.entered = field.content.get();
    for (auto &map : maps_) {
      follow(*map);
    }
    request(when);
  }

  // The setting that names one of a map's entries (x-ui-keys-of), such as the color scheme drawn
  // in, or none.
  Field *chooserOf(const Map &map) {
    for (auto &field : fields_) {
      const auto *keys = field->node ? field->node->find("x-ui-keys-of") : nullptr;
      if (!field->array && field->type == "string" && keys && keys->isString() &&
          path::join(field->domain, keys->asString()) == map.key) {
        return field.get();
      }
    }
    return nullptr;
  }

  // Shows the entry a map's chooser names once that names another, so the form opens on the color
  // scheme drawn in and moves to one chosen later, here or elsewhere. An entry a person picked to
  // look at stays shown until then.
  void follow(Map &map) {
    const auto *chooser = chooserOf(map);
    if (!chooser || chooser->content.get() == map.followed ||
        !visible(map, chooser->content.get())) {
      return;
    }
    map.followed = chooser->content.get();
    map.selected.set(map.followed);
  }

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
    map.added = 0;
    const auto *value = registry.get(map.key);
    if (value && value->isObject()) {
      for (const auto &[name, member] : value->asObject()) {
        auto entry = makeEntry(map, name);
        for (auto &field : entry->fields) {
          loadField(*field, registry);
        }
        map.entries.push_back(std::move(entry));
      }
    } else if (value && value->isArray() && !map.titleKey.empty()) {
      for (const auto &element : value->asArray()) {
        const auto *title = element.find(map.titleKey);
        auto entry = makeEntry(map, title && title->isString() ? title->asString() : "");
        entry->stored = element;
        restoreEntry(map, *entry, element);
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
    // An array element's fields are named by when they were made, which only tells them apart; its
    // values are read and written whole (loadMap, collectMap).
    entry->key = map.titleKey.empty() ? path::join(map.key, name)
                                      : path::join(map.key, "#" + std::to_string(map.added++));
    auto *form = target_;
    auto domain = std::move(domain_);
    target_ = &entry->fields;
    domain_ = map.domain;
    inEntry_ = true;
    if (typeOf(*map.entry) == "object") {
      addObject(*map.entry, entry->key, false);
    } else {
      addProperty(*map.entry, entry->key, "Value", false);
    }
    inEntry_ = false;
    target_ = form;
    domain_ = std::move(domain);
    if (!map.titleKey.empty()) {
      for (auto &field : entry->fields) {
        field->hidden = field->hidden || field->key == path::join(entry->key, map.titleKey);
      }
    }
    return entry;
  }

  // Whether a map's entries are one value each rather than an object of settings.
  static bool scalar(const Map &map) { return typeOf(*map.entry) != "object"; }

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

  // Whether a map holds edits saving would write.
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
  // shipped entry removed earlier comes back. Saving puts each shipped entry back to the layers
  // below the user's.
  void restoreMap(Map &map) {
    const auto *shipped = map.node->find("default");
    if (!map.titleKey.empty()) {
      for (auto &entry : map.entries) {
        entry->removed = true;
      }
      if (shipped && shipped->isArray()) {
        for (const auto &element : shipped->asArray()) {
          const auto *title = element.find(map.titleKey);
          auto entry = makeEntry(map, title && title->isString() ? title->asString() : "");
          entry->added = true;
          entry->stored = element;
          restoreEntry(map, *entry, element);
          map.entries.push_back(std::move(entry));
        }
      }
      const auto names = entryNames(map);
      map.selected.set(names.empty() ? std::string() : names.front());
      return;
    }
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
    const auto &entryKey = entry.key;
    for (auto &field : entry.fields) {
      const Value *value = nullptr;
      if (field->key == entryKey) {
        value = &shipped;
      } else if (field->key.size() > entryKey.size() + 1) {
        value = element(*field,
                        shipped.atPath(std::string_view(field->key).substr(entryKey.size() + 1)));
      }
      if (!value) {
        value = element(*field, field->node ? field->node->find("default") : nullptr);
      }
      if (value) {
        take(*field, *value);
        set(*field, *value);
      } else if (unsettable(*field)) {
        field->loaded.clear();
        clear(*field);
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

  // A domain's name in the list of pages: its title alone for the system's, as the list holds
  // little else, and its heading otherwise.
  static std::string pageTitle(const std::string &name, const Value &document) {
    const auto *title = document.find("title");
    return name.rfind("system.", 0) == 0 && title && title->isString() ? title->asString()
                                                                       : heading(name, document);
  }

  static std::string typeOf(const Value &node) {
    const auto *type = node.find("type");
    return type && type->isString() ? type->asString() : std::string();
  }

  // A control's caption: the schema's title, then any range and unit it declares, so the user knows
  // the limits before entering a value. A control that shows them itself, as a slider and a spin
  // box do, or that offers only values within them, is captioned by the title alone.
  static std::string caption(const Value &node, const std::string &fallback, bool limits = true) {
    const auto *title = node.find("title");
    std::string result = title && title->isString() ? title->asString() : fallback;
    if (!limits) {
      return result;
    }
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

  void addMap(const Value &node, const std::string &key, const std::string &name,
              const Value &entry, std::string titleKey) {
    auto map = std::make_unique<Map>();
    map->key = key;
    map->title = caption(node, name);
    map->domain = domain_;
    map->node = &node;
    map->entry = &entry;
    map->titleKey = std::move(titleKey);
    if (const auto *noun = node.find("x-ui-entry-noun"); noun && noun->isString()) {
      map->noun = noun->asString();
    }
    const auto *names = node.find("x-ui-entry-names");
    map->applications = names && names->isString() && names->asString() == "applications";
    add(key, map->title, "map", node).map = map.get();
    maps_.push_back(std::move(map));
  }

  void addProperty(const Value &node, const std::string &key, const std::string &name,
                   bool readOnly) {
    const auto type = typeOf(node);
    if (type == "object" && isMap(node)) {
      // A map in a map's entry, and a read-only one, are left to the file and the command line.
      if (inEntry_ || readOnly) {
        return;
      }
      addMap(node, key, name, *node.find("additionalProperties"), {});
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

    const bool slider = rangeOf(type, &node, "slider").has_value();
    const auto spin = rangeOf(type, &node, "spin");
    const bool presets = node.find("x-ui-presets") != nullptr;
    auto &field =
        add(key, caption(node, name, readOnly || (!slider && !spin && !presets)), type, node);
    field.readOnly = readOnly;
    if (const auto *hidden = node.find("x-ui-hidden");
        hidden && hidden->isBoolean() && hidden->asBoolean()) {
      field.hidden = true;
    }
    if (spin) {
      field.range = text::format(*node.find("minimum")) + " to " +
                    text::format(*node.find("maximum")) + unitOf(node, true);
    }
    if (const auto *kind = node.find("x-ui-control");
        applications && kind && kind->isString() && kind->asString() == "application") {
      for (const auto &choice : applications()) {
        field.choices.emplace_back(choice.value);
        field.titles.push_back(choice.title);
      }
      return;
    }
    if (const auto *choices = presets ? node.find("x-ui-presets") : node.find("enum");
        choices && choices->isArray()) {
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

  // An array of a fixed length is one control per element. One that varies is a list to add to,
  // remove from and reorder if its items are single values, or a map's entries by a name if they
  // are objects and the schema says which member names one (x-ui-entry-title); others are edited
  // in the file or from the command line.
  void addArray(const Value &node, const std::string &key, const std::string &name, bool readOnly) {
    const auto *items = node.find("items");
    const auto *minimum = node.find("minItems");
    const auto *maximum = node.find("maxItems");
    if (items == nullptr) {
      return;
    }
    if (minimum == nullptr || maximum == nullptr || !minimum->isInteger() ||
        !maximum->isInteger() || minimum->asInteger() != maximum->asInteger() ||
        minimum->asInteger() <= 0) {
      if (const auto type = typeOf(*items);
          type == "string" || type == "integer" || type == "number") {
        add(key, caption(node, name), "array", node).readOnly = readOnly;
      } else if (const auto *title = node.find("x-ui-entry-title");
                 type == "object" && title && title->isString() && !readOnly && !inEntry_) {
        addMap(node, key, name, *items, title->asString());
      }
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

  // Shows a value, as complete as a choice made.
  static void set(Field &field, const Value &value) {
    if (field.type == "boolean") {
      field.flag.set(value.isBoolean() && value.asBoolean());
      return;
    }
    field.content.set(text::format(value));
    field.entered = field.content.get();
  }

  // Empties a field, as complete as a choice made.
  static void clear(Field &field) {
    field.content.set(std::string());
    field.entered.clear();
  }

  // Whether its edit is complete: its control said so, or it has no text to type.
  static bool ready(const Field &field) {
    return field.type == "boolean" || field.content.get() == field.entered;
  }

  // Whether an edit is complete but has no value to write: empty, where the schema has no empty
  // spelling and emptying it does not unset it.
  static bool blank(const Field &field) {
    return field.type != "boolean" && field.type != "object" && field.type != "array" &&
           !field.map && field.content.get().empty() && !emptyAllowed(field) && !unsettable(field);
  }

  // What waits for a value before it can be saved: the first complete edit, in any domain and not
  // only the one shown, that has none, named by where it is; nothing when every edit has one. A
  // field left alone may be empty: an optional key the store does not hold, such as a plumbing
  // rule's file when the rule makes a URL. So may one that emptying resets (unsettable), and one
  // still being typed.
  std::string missing() const {
    auto filled = [](const std::vector<std::unique_ptr<Field>> &fields, const Field &field) {
      return field.readOnly || !ready(field) || !blank(field) ||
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
        return place(*field) + titled(fields_, *field) + " needs a value.";
      }
    }
    for (const auto &map : maps_) {
      for (const auto &entry : map->entries) {
        for (const auto &field : entry->fields) {
          // An entry that is one value has nothing to write until it has that value.
          const bool empty = entry->added && scalar(*map) && field->content.get().empty();
          if (!entry->removed && (empty || !filled(entry->fields, *field))) {
            return place(*field) + map->title + " / " + entry->name + " / " +
                   titled(entry->fields, *field) + " needs a value.";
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

  // Whether emptying a field unsets its key, which saving then resets: one with no default and no
  // empty spelling, such as a color a scheme makes from its accent unless it is given one. The
  // value of the layers below the user's, if they hold one, comes back.
  static bool unsettable(const Field &field) {
    return field.node && !field.readOnly && !field.array && !field.map && field.type != "object" &&
           field.type != "boolean" && field.type != "array" && !field.node->find("default") &&
           !emptyAllowed(field);
  }

  void collect(const Group &group, Changes &changes, bool finished, Outcome &outcome) const {
    for (size_t index = group.first; index < group.first + group.count; ++index) {
      const auto &field = *fields_[index];
      if (field.map) {
        collectMap(*field.map, changes, finished, outcome);
        continue;
      }
      collectField(fields_, group.first, group.count, field, changes, finished, outcome);
    }
  }

  // An entry added here is written as an empty object, which takes its entry schema's defaults,
  // then with any of its settings edited since. One that is a single value waits for it.
  static void collectMap(const Map &map, Changes &changes, bool finished, Outcome &outcome) {
    if (!map.titleKey.empty()) {
      collectArray(map, changes, finished, outcome);
      return;
    }
    for (const auto &entry : map.entries) {
      const auto &key = entry->key;
      if (entry->removed) {
        if (!entry->added) {
          changes.removals.push_back(key);
        }
        continue;
      }
      if (entry->added && scalar(map) &&
          std::ranges::none_of(entry->fields, [&](const auto &field) {
            return written(entry->fields, 0, entry->fields.size(), *field);
          })) {
        changes.held.insert(key);
        continue;
      }
      if (entry->reset) {
        changes.resets.push_back(key);
      }
      if (entry->added && !scalar(map)) {
        changes.updates.push_back({key, Value(Value::Object{})});
      }
      for (const auto &field : entry->fields) {
        collectField(entry->fields, 0, entry->fields.size(), *field, changes, finished, outcome);
      }
    }
  }

  // An array is written whole if any entry changed: each element as it was, with what was edited
  // of it, so members the form has no control for are kept. One edit not ready holds it all.
  static void collectArray(const Map &map, Changes &changes, bool finished, Outcome &outcome) {
    bool changed = false;
    Value::Array elements;
    for (const auto &entry : map.entries) {
      changed = changed || entry->added || entry->removed;
      if (entry->removed) {
        continue;
      }
      Value element = entry->stored.isObject() ? entry->stored : Value(Value::Object{});
      for (const auto &field : entry->fields) {
        if (field->type == "object" || field->readOnly || !edited(*field)) {
          continue;
        }
        changed = true;
        Diagnostic why;
        Value single;
        if (waits(entry->fields, 0, entry->fields.size(), *field, finished, why) ||
            !value(*field, single, why)) {
          if (!why.message.empty()) {
            outcome.refuse(std::move(why));
          }
          changes.held.insert(map.key);
          return;
        }
        element.setPath(field->key.substr(entry->key.size() + 1), std::move(single));
      }
      elements.push_back(std::move(element));
    }
    if (changed) {
      changes.updates.push_back({map.key, Value(std::move(elements))});
    }
  }

  // Whether an edit, or for an array element any of its array's, waits in its control: being typed
  // with `finished`, without a value, or, saying why, not of its type.
  static bool waits(const std::vector<std::unique_ptr<Field>> &fields, size_t first, size_t count,
                    const Field &field, bool finished, Diagnostic &why) {
    auto one = [&](const Field &each) {
      if ((finished && !ready(each)) || blank(each)) {
        return true;
      }
      Value parsed;
      return !(unsettable(each) && each.content.get().empty()) && !value(each, parsed, why);
    };
    if (!field.array) {
      return one(field);
    }
    for (size_t index = first; index < first + count; ++index) {
      const auto &other = *fields[index];
      if (other.array && other.key == field.key && one(other)) {
        return true;
      }
    }
    return false;
  }

  // One control's edit, if it has one and it is complete. An array's elements are among
  // `fields[first, first+count)`, and the array is written whole when any element was edited. An
  // unsettable field emptied is reset.
  static void collectField(const std::vector<std::unique_ptr<Field>> &fields, size_t first,
                           size_t count, const Field &field, Changes &changes, bool finished,
                           Outcome &outcome) {
    if (field.type == "object" || field.readOnly || !written(fields, first, count, field)) {
      return;
    }
    if (Diagnostic why; waits(fields, first, count, field, finished, why)) {
      if (!why.message.empty()) {
        outcome.refuse(std::move(why));
      }
      changes.held.insert(field.key);
      return;
    }
    if (unsettable(field) && field.content.get().empty()) {
      changes.resets.push_back(field.key);
      return;
    }
    Value single;
    Diagnostic why;
    (void)value(field, single, why);
    auto &updates = changes.updates;
    if (field.array) {
      if (updates.empty() || updates.back().path != field.key) {
        updates.push_back({field.key, Value(Value::Array{})});
      }
      updates.back().value.asArray().push_back(std::move(single));
      return;
    }
    updates.push_back({field.key, std::move(single)});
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

  // The range of a number annotated as this kind of control. Unsupported or incomplete annotations
  // leave the ordinary numeric text field.
  static std::optional<SliderRange> rangeOf(std::string_view type, const Value *schema,
                                            std::string_view kind) {
    if (!schema || (type != "number" && type != "integer")) {
      return {};
    }
    const auto *control = schema->find("x-ui-control");
    const auto *minimum = schema->find("minimum");
    const auto *maximum = schema->find("maximum");
    const auto *step = schema->find("x-ui-step");
    if (!control || !control->isString() || control->asString() != kind || !minimum ||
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
    if (type == "integer" &&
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

  // Adds what shows a field to `into`: its row or rows, with the schema's description as their
  // tooltip and disabled while the setting another one depends on says so.
  void control(Field &field, std::vector<ui::Element> &into) {
    if (field.hidden) {
      return;
    }
    const size_t first = into.size();
    controlRows(field, into);
    const bool enabled = available(field);
    auto tip = tooltip(field);
    for (size_t index = first; index < into.size(); ++index) {
      decorate(into[index], enabled, tip);
    }
  }

  static void decorate(ui::Element &element, bool enabled, const std::string &tip) {
    element.enabled = element.enabled && enabled;
    if (element.tooltip.empty()) {
      element.tooltip = tip;
    }
    for (auto &child : element.children) {
      decorate(child, enabled, tip);
    }
  }

  // Its description, and the limits its caption has no room for.
  static std::string tooltip(const Field &field) {
    const auto *schema = field.array && field.node ? field.node->find("items") : field.node;
    const auto *description = schema ? schema->find("description") : nullptr;
    auto text = description && description->isString() ? description->asString() : std::string();
    if (!field.range.empty()) {
      text += (text.empty() ? "" : "\n") + field.range + ".";
    }
    return text;
  }

  // Whether the setting the schema makes this one depend on, `x-ui-enabled-when` naming a sibling
  // key and the value it has to have, has it. A sibling that is not there is no reason to disable.
  bool available(const Field &field) {
    const auto *schema = field.array && field.node ? field.node->find("items") : field.node;
    const auto *when = schema ? schema->find("x-ui-enabled-when") : nullptr;
    const auto *key = when && when->isObject() ? when->find("key") : nullptr;
    const auto *wanted = when && when->isObject() ? when->find("value") : nullptr;
    const auto dot = field.key.rfind('.');
    if (!key || !key->isString() || !wanted || dot == std::string::npos) {
      return true;
    }
    const auto *sibling = this->field(field.key.substr(0, dot + 1) + key->asString());
    if (!sibling) {
      return true;
    }
    return sibling->type == "boolean"
               ? wanted->isBoolean() && sibling->flag.get() == wanted->asBoolean()
               : sibling->content.get() == text::format(*wanted);
  }

  static std::string unitOf(const Value &node, bool spaced) {
    const auto *unit = node.find("x-ui-unit");
    if (!unit || !unit->isString()) {
      return {};
    }
    const auto &name = unit->asString();
    const bool joined = name == "%" || name == "x";
    return (spaced || !joined ? " " : "") + name;
  }

  void controlRows(Field &field, std::vector<ui::Element> &into) {
    using namespace ui;
    if (field.map) {
      mapControl(*field.map, into);
      return;
    }
    if (field.type == "object") {
      auto heading = label(field.key, field.title, LabelStyle::Heading);
      heading.height = textHeight(26);
      into.push_back(std::move(heading));
      return;
    }
    // Each setting is one line: its label in the column the form's labels share, then its control.
    const auto id = identity(field);
    if (field.readOnly) {
      auto shown = field.type == "boolean" ? std::string(field.flag.get() ? "true" : "false")
                                           : field.content.get();
      for (size_t i = 0; i < field.choices.size(); ++i) {
        if (text::format(field.choices[i]) == shown) {
          shown = field.titles[i];
        }
      }
      into.push_back(
          labelled(id, label(id + "-label", field.title), {label(id + "-value", shown)}));
      return;
    }
    // A check box carries its own title after the box, as in Windows, so its label column is empty
    // and the box lines up with the other controls.
    if (field.type == "boolean") {
      into.push_back(indicated(id + "-row", label(id + "-label", ""),
                               checkbox(id, title(field), field.flag.bind(),
                                        {lifetime.token(), [this] { request(Saving::Now); }})));
      return;
    }
    if (field.type == "array") {
      listControl(field, id, into);
      return;
    }
    if (!field.choices.empty()) {
      if (const auto *kind = field.node ? field.node->find("x-ui-control") : nullptr;
          kind && kind->isString() &&
          (kind->asString() == "dropdown" || kind->asString() == "application")) {
        dropdownControl(field, id, into);
        return;
      }
      std::vector<Element> choices;
      for (size_t i = 0; i < field.choices.size(); ++i) {
        auto spelling = text::format(field.choices[i]);
        choices.push_back(
            radioButton(id + "-" + spelling, field.titles[i], spelling, field.content.bind(),
                        {lifetime.token(), [this, &field] { changed(field, Saving::Now); }}));
      }
      into.push_back(indicated(id + "-choices", label(id + "-name", title(field)),
                               column(id + "-options", std::move(choices)), true));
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
        into.push_back(labelled(
            id + "-row", label(id + "-label", title(field)),
            {comboBox(id, std::move(names), field.content.bind(),
                      {lifetime.token(), [this, &field] { changed(field, Saving::Now); }})}));
        return;
      }
    }
    if (const auto *kind = schema ? schema->find("x-ui-control") : nullptr;
        kind && kind->isString() && kind->asString() == "font" && field.type == "string" &&
        fontFamilies) {
      fontControl(field, id, *schema, into);
      return;
    }
    if (auto range = rangeOf(field.type, schema, "spin")) {
      std::vector<Element> controls;
      // A step settles as a slider does; a number typed is saved once it is finished.
      controls.push_back(
          spinBox(id, field.title, field.content.bind(),
                  {.minimum = range->minimum,
                   .maximum = range->maximum,
                   .step = range->step,
                   .finished = {lifetime.token(), [this, &field] { changed(field, Saving::Now); }}},
                  {lifetime.token(), [this, &field] { changed(field, Saving::Settled); }}));
      if (const auto *unit = schema->find("x-ui-unit"); unit && unit->isString()) {
        controls.push_back(label(id + "-unit", unit->asString()));
      }
      into.push_back(
          labelled(id + "-row", label(id + "-label", title(field)), std::move(controls)));
      return;
    }
    if (auto range = rangeOf(field.type, schema, "slider")) {
      Value number;
      if (text::parse(field.content.get(), field.type, number) && number.isNumber()) {
        field.number.set(static_cast<float>(number.asNumber()));
      }
      auto track = slider(id, title(field), field.number.bind(), range->minimum, range->maximum,
                          range->step, std::min(range->maximum - range->minimum, 10 * range->step),
                          {lifetime.token(), [this, &field, range = *range] {
                             slide(field, range);
                             changed(field, Saving::Settled);
                           }});
      track.width = fill().atMost(kControl);
      auto readout = label(id + "-value", field.content.get() + unitOf(*schema, false));
      readout.width = content().atLeast(64);
      into.push_back(labelled(id + "-row", label(id + "-label", title(field)),
                              {std::move(track), std::move(readout)}));
      return;
    }
    const auto *format = schema ? schema->find("format") : nullptr;
    if (field.type == "string" && format && format->isString() && format->asString() == "color") {
      into.push_back(labelled(
          id + "-row", label(id + "-label", title(field)),
          {colorPicker(id, title(field), field.content.bind(),
                       {lifetime.token(), [this, &field] { changed(field, Saving::Settled); }})}));
      return;
    }
    into.push_back(labelled(id + "-row", label(id + "-label", title(field)), {field_(field)}));
  }

  // A choice as a drop-down of its titles, for a list too long for radio buttons or values with
  // better names. A value it does not list, as a number between its presets or an application no
  // longer installed, is shown as it is spelled.
  void dropdownControl(Field &field, const std::string &id, std::vector<ui::Element> &into) {
    using namespace ui;
    auto titles = field.titles;
    auto current = field.content.get();
    if (const auto *unit = field.node ? field.node->find("x-ui-unit") : nullptr;
        unit && unit->isString() && !current.empty()) {
      current += " " + unit->asString();
    }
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
                                         changed(field, Saving::Now);
                                       }})}));
  }

  // A font family as a drop-down of the installed ones, or of those with fixed-pitch faces with
  // `x-ui-font: "fixed"`. A family not installed is still shown, as what the setting says.
  void fontControl(Field &field, const std::string &id, const Value &schema,
                   std::vector<ui::Element> &into) {
    using namespace ui;
    const auto *pitch = schema.find("x-ui-font");
    auto families = fontFamilies(pitch && pitch->isString() && pitch->asString() == "fixed");
    const auto &value = field.content.get();
    if (!value.empty() && std::find(families.begin(), families.end(), value) == families.end()) {
      families.push_back(value);
    }
    into.push_back(
        labelled(id + "-row", label(id + "-label", title(field)),
                 {comboBox(id, std::move(families), field.content.bind(),
                           {lifetime.token(), [this, &field] { changed(field, Saving::Now); }})}));
  }

  // A list of values to add to, remove from and reorder: the rows, with what edits them beside
  // them, and below them a field to add one by. The whole list is the field's content, in its JSON
  // spelling, so it loads, compares and saves as any other value does.
  void listControl(Field &field, const std::string &id, std::vector<ui::Element> &into) {
    using namespace ui;
    const auto values = listValues(field);
    std::vector<std::string> rows;
    for (const auto &value : values) {
      rows.push_back(text::format(value));
    }
    auto selected = field.row.get();
    if (selected && *selected >= rows.size()) {
      selected = rows.empty() ? std::nullopt : std::optional<size_t>(rows.size() - 1);
      field.row.set(selected);
    }
    const bool any = selected.has_value();
    auto action = [this, &field](auto &&act) {
      return ui::Action{lifetime.token(), [this, &field, act] {
                          act(field);
                          changed(field, Saving::Now);
                        }};
    };
    auto rowsBox = listBox(id, std::move(rows), field.row.bind());
    // Five rows inside its frame, each growing with the text.
    rowsBox.height = textHeight(92, 5);
    rowsBox.width = fill();
    auto wide = [](Element element) {
      element.width = content().atLeast(88);
      return element;
    };
    auto buttons = column(
        id + "-edit",
        {wide(button(id + "-up", "Move up", action([](Field &item) { moveItem(item, -1); }),
                     any && *selected > 0)),
         wide(button(id + "-down", "Move down", action([](Field &item) { moveItem(item, 1); }),
                     any && *selected + 1 < values.size())),
         wide(button(id + "-remove", "Remove", action([](Field &item) { removeItem(item); }),
                     any))});
    auto typed = ui::field(id + "-item", "", field.item.bind(), {.compact = true});
    auto add = [this, &field] { addItem(field); };
    typed.action = {lifetime.token(), add};
    auto adding = row(id + "-add-row", {std::move(typed),
                                        wide(button(id + "-add", "Add", {lifetime.token(), add}))});
    into.push_back(labelled(
        id + "-row", label(id + "-label", title(field)),
        {column(id + "-editor",
                {row(id + "-rows", {std::move(rowsBox), std::move(buttons)}), std::move(adding)})},
        {.alignTop = true}));
  }

  static std::vector<Value> listValues(const Field &field) {
    Value list;
    if (field.content.get().empty() || !text::parse(field.content.get(), "array", list) ||
        !list.isArray()) {
      return {};
    }
    return list.asArray();
  }

  static void setList(Field &field, std::vector<Value> values) {
    field.content.set(text::format(Value(Value::Array(std::move(values)))));
  }

  static void moveItem(Field &field, int by) {
    auto values = listValues(field);
    const auto selected = field.row.get();
    if (!selected || *selected + by >= values.size()) {
      return;
    }
    std::swap(values[*selected], values[*selected + by]);
    field.row.set(*selected + by);
    setList(field, std::move(values));
  }

  static void removeItem(Field &field) {
    auto values = listValues(field);
    const auto selected = field.row.get();
    if (!selected || *selected >= values.size()) {
      return;
    }
    values.erase(values.begin() + static_cast<long>(*selected));
    setList(field, std::move(values));
  }

  // Adds what was typed after the selected row, or at the end, as a value of the items' type.
  // Refused, with the reason in the status bar, if it is empty or already listed.
  void addItem(Field &field) {
    const auto typed = field.item.get();
    if (typed.empty()) {
      status = "Type an item to add first.";
      return;
    }
    auto values = listValues(field);
    const auto *items = field.node ? field.node->find("items") : nullptr;
    Value added;
    if (!text::parse(typed, items ? typeOf(*items) : "string", added)) {
      status = typed + " is not a value " + field.title + " can hold.";
      return;
    }
    if (std::find(values.begin(), values.end(), added) != values.end()) {
      status = typed + " is already in " + field.title + ".";
      return;
    }
    const auto selected = field.row.get();
    const size_t at = selected && *selected < values.size() ? *selected + 1 : values.size();
    values.insert(values.begin() + static_cast<long>(at), std::move(added));
    field.row.set(at);
    field.item.set(std::string());
    setList(field, std::move(values));
    status = "Added " + typed + ".";
    changed(field, Saving::Now);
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
                                   changed(field, Saving::Now);
                                 }}));
    if (!places.empty()) {
      controls.push_back(comboBox(id + "-place", std::move(places), field.place.bind(),
                                  {lifetime.token(), [this, &field] {
                                     field.content.set(field.region.get() + "/" +
                                                       unspaced(field.place.get()));
                                     changed(field, Saving::Now);
                                   }}));
    }
    into.push_back(labelled(id + "-row", label(id + "-label", title(field)), std::move(controls)));
  }

  // A path to a file as its text field and Browse beside it, which asks `browse` for a file of the
  // kinds `x-ui-file-types` lists: objects with a `name` and lower-case `extensions`.
  void fileControl(Field &field, const std::string &id, const Value &schema,
                   std::vector<ui::Element> &into) {
    using namespace ui;
    std::vector<ui::files::Filter> types;
    if (const auto *listed = schema.find("x-ui-file-types"); listed && listed->isArray()) {
      for (const auto &type : listed->asArray()) {
        const auto *name = type.isObject() ? type.find("name") : nullptr;
        const auto *extensions = type.isObject() ? type.find("extensions") : nullptr;
        if (!name || !name->isString() || !extensions || !extensions->isArray()) {
          continue;
        }
        ui::files::Filter filter{name->asString(), {}};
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
                          bool(browse));
    into.push_back(labelled(id + "-row", label(id + "-label", title(field)),
                            {field_(field), std::move(chooser)}));
  }

  // A map as a heading, then its entries to choose from with Remove beside them, a name to add one
  // by, unless programs do, and the chosen entry's settings.
  void mapControl(Map &map, std::vector<ui::Element> &into) {
    using namespace ui;
    auto heading = label(map.key, map.title, LabelStyle::Heading);
    heading.height = textHeight(26);
    into.push_back(std::move(heading));
    auto named = map.noun;
    named[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(named[0])));
    auto names = entryNames(map);
    if (names.empty()) {
      into.push_back(labelled(map.key + "-entries-row", label(map.key + "-entries-label", named),
                              {label(map.key + "-none", "None")}));
    } else {
      auto entries = map.applications
                         ? applicationEntries(map, std::move(names))
                         : comboBox(map.key + "-entries", std::move(names), map.selected.bind());
      into.push_back(labelled(map.key + "-entries-row", label(map.key + "-entries-label", named),
                              {std::move(entries), button(map.key + "-remove", "Remove",
                                                          {lifetime.token(), [this, &map] {
                                                             removeEntry(map, map.selected.get());
                                                           }})}));
    }
    if (!map.applications) {
      addingControl(map, into);
    }
    if (auto *entry = find(map, map.selected.get()); entry && !entry->removed) {
      for (auto &field : entry->fields) {
        control(*field, into);
      }
    }
  }

  // A drop-down of a map's applications by the names people know them by, or for one that is not
  // installed, or whose name another has, as the map's key names it.
  ui::Element applicationEntries(Map &map, std::vector<std::string> names) {
    std::vector<std::string> titles;
    for (const auto &name : names) {
      auto title = applicationName ? applicationName(name) : std::string();
      titles.push_back(title.empty() || std::ranges::contains(titles, title) ? name : title);
      if (name == map.selected.get()) {
        map.shown.set(titles.back());
      }
    }
    return ui::comboBox(map.key + "-entries", titles, map.shown.bind(),
                        {lifetime.token(), [&map, names, titles] {
                           auto at = std::ranges::find(titles, map.shown.get()) - titles.begin();
                           if (static_cast<size_t>(at) < names.size()) {
                             map.selected.set(names[static_cast<size_t>(at)]);
                           }
                         }});
  }

  // A name to add an entry by, and Add.
  void addingControl(Map &map, std::vector<ui::Element> &into) {
    using namespace ui;
    auto name = ui::field(map.key + "-name", "", map.name.bind(), {.compact = true});
    name.width = fill().atMost(kControl);
    // Enter adds the entry named, as Add does.
    name.action = {lifetime.token(), [this, &map] { addEntry(map, map.name.get()); }};
    into.push_back(
        labelled(map.key + "-add-row", label(map.key + "-add-label", "New " + map.noun),
                 {std::move(name), button(map.key + "-add", "Add", {lifetime.token(), [this, &map] {
                                                                      addEntry(map, map.name.get());
                                                                    }})}));
  }

  // A row of the grid holding check boxes or radio buttons, whose indicators are drawn at their
  // left edge: 2 units further in than the other rows' controls start, so that they line up with
  // the white of a field or drop-down, inside its two-unit ring of face, and a slider's channel.
  // The row has no gap of its own, and a spacer in its place is that much wider.
  static ui::Element indicated(std::string key, ui::Element caption, ui::Element boxes,
                               bool alignTop = false) {
    constexpr ui::Arrangement kRow{};
    auto lead = ui::spacer(key + "-lead");
    lead.width = kRow.gap + 2;
    return ui::labelled(std::move(key), std::move(caption), {std::move(lead), std::move(boxes)},
                        {.gap = 0, .alignTop = alignTop});
  }

  static std::string suffix(const Field &field) {
    return field.array ? "-" + std::to_string(field.element) : std::string();
  }

  // What keys a field's control: its key, with any slash a map entry's name holds, as a media
  // type's does, spelled as an element's key can hold it.
  static std::string identity(const Field &field) {
    auto id = field.key + suffix(field);
    std::replace(id.begin(), id.end(), '/', '|');
    return id;
  }

  // A field without its own caption, since its label is beside it: compact, with no hint. What is
  // typed is saved once it is finished: focus leaves it, the window loses focus, or Enter.
  ui::Element field_(Field &item) {
    ui::Action finish{lifetime.token(), [this, &item] { changed(item, Saving::Now); }};
    ui::FieldOptions options{.compact = true, .finished = finish};
    const auto *schema = item.array && item.node ? item.node->find("items") : item.node;
    const auto *maximum = schema ? schema->find("maxLength") : nullptr;
    if (maximum && maximum->isInteger() && maximum->asInteger() >= 0) {
      options.maxLength = std::min(options.maxLength, static_cast<size_t>(maximum->asInteger()));
    }
    auto made = ui::field(identity(item), "", item.content.bind(), options);
    made.action = std::move(finish);
    return made;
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

  // The row selected in the list of pages: a domain, or a page after them.
  ui::State<std::optional<size_t>> shown_{std::nullopt};

  // The domain whose Restore defaults asks to be confirmed, or none.
  std::string confirming_;

  // zoneTable's zones, once read.
  bool zonesRead_ = false;
  std::map<std::string, std::vector<std::string>> zones_;
};

} // namespace desktop::settings

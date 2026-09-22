#pragma once
#include "text.h"
#include <algorithm>
#include <memory>
#include <settings/registry.h>
#include <string>
#include <ui/controls.h>
#include <vector>

namespace desktop::settings {

// The settings form, built from the installed schemas rather than written out by hand.
//
// One control per leaf key. **The schema chooses the control**: a boolean is a checkbox, a property
// with an `enum` is a row of buttons, and anything else is a text field whose caption carries the
// title, the range and the unit the schema declares. Objects become headed groups, and an array of
// booleans becomes a group of checkboxes. A schema property is all it takes to add a setting here;
// nothing in this file names one.
//
// The only presentation annotation read so far is `x-ui-unit`, which a caption carries. Everything
// else the control choice needs is standard JSON Schema; a key under `"readOnly": true` is a label
// showing its value rather than a control.
class Form {
public:
  // What one control edits. The value lives as text or as a flag because that is what the controls
  // bind to; `type` is what turns it back into a Value of the right kind on apply.
  struct Field {
    std::string key;   // fully qualified, and the control's identity
    std::string title; // the caption, with range and unit already in it
    std::string type;  // the schema's type name
    const Value *node = nullptr;
    std::vector<Value> choices; // non-empty when the schema declares an enum
    size_t element = 0;         // index within an array-valued key
    bool array = false;
    bool readOnly = false; // shown, but never collected: the store would refuse it

    ui::State<std::string> content{std::string()};
    ui::State<bool> flag{false};

    // What the store held when this control last took a value from it, in the control's own
    // spelling. A control that differs from it has been edited here, and only edited controls are
    // written back.
    std::string loaded;
    bool loadedFlag = false;
    // Set when the store's value changed underneath an edit. The edit is kept, and the caption
    // names the new value while the two differ.
    bool external = false;
  };

  ui::Lifetime lifetime;
  bool busy = false;
  std::string status = "Preview preferences; changes stay in this window.";
  std::function<void()> save;

  // Builds the controls from every domain's schema and fills them from its current values. Domains
  // are ordered with `system` first and then the rest, each alphabetically, because a settings
  // window that opened on one application's preferences would be a strange thing.
  void build(const Registry &registry) {
    fields_.clear();
    groups_.clear();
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
      addObject(store->schema().document(), name, *store, store->schema().readOnly({}));
      groups_.back().count = fields_.size() - groups_.back().first;
    }
    load(registry);
  }

  // Fills every control from the registry's current values, discarding any edits.
  void load(const Registry &registry) {
    for (auto &owned : fields_) {
      auto &field = *owned;
      if (const auto *value = element(field, registry.get(field.key))) {
        take(field, *value);
        set(field, *value);
      }
      field.external = false;
    }
  }

  // Takes one domain's current values after its store changed. A control that has not been edited
  // shows the new value. **An edited control keeps the edit**: the new value becomes what the edit
  // is compared against, and the caption names it until the two agree or the edit is applied. A
  // read-only key has no edit to keep. False when no control's value changed.
  bool refresh(const Registry &registry, std::string_view domain) {
    bool changed = false, kept = false;
    for (const auto &group : groups_) {
      if (group.name != domain) {
        continue;
      }
      for (size_t index = group.first; index < group.first + group.count; ++index) {
        auto &field = *fields_[index];
        const auto *value =
            field.type == "object" ? nullptr : element(field, registry.get(field.key));
        const bool editing = !field.readOnly && edited(field);
        if (value == nullptr || !take(field, *value)) {
          continue;
        }
        changed = true;
        if (!editing) {
          set(field, *value);
          continue;
        }
        field.external = true;
        kept = true;
      }
    }
    if (kept) {
      status = "Changed elsewhere while being edited here; Apply keeps the edits.";
    } else if (changed) {
      status = "Updated with a change made elsewhere.";
    }
    return changed;
  }

  // Puts every control back to what its schema declares, without writing anything.
  void restoreDefaults() {
    for (auto &owned : fields_) {
      auto &field = *owned;
      const auto *node = field.node;
      if (const auto *fallback = element(field, node ? node->find("default") : nullptr)) {
        set(field, *fallback);
      }
    }
    status = "Preview defaults restored.";
  }

  // Writes the edited controls back, one domain at a time. A domain is the unit a file and a
  // validation cover, so each is updated atomically and saved on its own; the first that will not
  // validate stops the rest, and the ones already written stay written. A key that was not edited
  // here is not written, so a value another writer saved stays in the file. An array is written
  // whole when any of its elements was edited.
  bool apply(Registry &registry, Diagnostic &error) {
    for (const auto &group : groups_) {
      std::vector<SettingUpdate> updates;
      if (!collect(group, updates, error)) {
        return false;
      }
      if (updates.empty()) {
        continue;
      }
      auto *store = registry.domain(group.name);
      if (store == nullptr) {
        error = {group.name, "is not an installed settings domain"};
        return false;
      }
      // A store speaks its own domain's paths, so the domain name comes off on the way in and goes
      // back on whatever it says about a key, which is what makes a failure name the key a person
      // typed rather than the tail of it.
      for (auto &update : updates) {
        update.path.erase(0, group.name.size() + 1);
      }
      if (!store->setMany(updates, error) || !store->save(error)) {
        error.path = error.path.empty() ? group.name : group.name + "." + error.path;
        return false;
      }
      // Back from the store, so that an edit spelled "1.50" shows as the "1.5" that was saved.
      for (size_t index = group.first; index < group.first + group.count; ++index) {
        auto &field = *fields_[index];
        if (const auto *value = element(field, registry.get(field.key))) {
          take(field, *value);
          set(field, *value);
        }
        field.external = false;
      }
    }
    return true;
  }

  bool empty() const { return fields_.empty(); }

  // The control editing a key, for a test that has to type into one.
  Field *field(std::string_view key) {
    for (auto &candidate : fields_) {
      if (candidate->key == key && !candidate->array) {
        return candidate.get();
      }
    }
    return nullptr;
  }

  ui::Element view() {
    using namespace ui;
    std::vector<Element> body{label("title", "Settings")};
    if (fields_.empty()) {
      body.push_back(label("empty", "No settings schemas are installed."));
    }
    for (const auto &group : groups_) {
      body.push_back(label("group-" + std::to_string(&group - groups_.data()), group.heading));
      for (size_t index = group.first; index < group.first + group.count;) {
        // An array's elements go in a scroll of their own, so that a long one does not push the
        // rest of the form off the window.
        if (fields_[index]->array) {
          const auto key = fields_[index]->key;
          std::vector<Element> items;
          while (index < group.first + group.count && fields_[index]->array &&
                 fields_[index]->key == key) {
            control(index, items);
            ++index;
          }
          body.push_back(scroll(key + "-items", std::move(items), 160));
          continue;
        }
        control(index, body);
        ++index;
      }
    }
    body.push_back(button("apply", busy ? "Applying..." : "Apply",
                          {lifetime.token(),
                           [this] {
                             if (save) {
                               save();
                             }
                           }},
                          !busy && complete()));
    body.push_back(button("reset", "Restore defaults",
                          {lifetime.token(), [this] { restoreDefaults(); }}, !busy));
    body.push_back(label("status", status));
    body.push_back(label("help", "Tab / Shift+Tab: focus. Space: toggle. Arrows: edit or scroll."));
    return scroll("settings", std::move(body));
  }

private:
  struct Group {
    std::string name; // the domain these fields belong to
    std::string heading;
    size_t first = 0;
    size_t count = 0;
  };

  // Fields are built in place: ui::State is neither copyable nor movable, so one cannot be made
  // somewhere else and put here.
  Field &add(std::string key, std::string title, std::string type, const Value &node) {
    fields_.push_back(std::make_unique<Field>());
    auto &field = *fields_.back();
    field.key = std::move(key);
    field.title = std::move(title);
    field.type = std::move(type);
    field.node = &node;
    return field;
  }

  // A domain's heading is its path with the last component replaced by whatever its schema calls
  // itself: "System / Display", "Apps / Settings".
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

  // The caption a control carries: the schema's title, then whatever of the range and the unit it
  // declares. A person editing a number needs to know what it may be before being told it may not.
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

  void addObject(const Value &node, const std::string &prefix, const Store &store, bool readOnly) {
    const auto *properties = node.find("properties");
    if (properties == nullptr || !properties->isObject()) {
      return;
    }
    for (const auto &entry : properties->asObject()) {
      addProperty(entry.second, prefix + "." + entry.first, entry.first, store,
                  readOnly || marked(entry.second));
    }
  }

  void addProperty(const Value &node, const std::string &key, const std::string &name,
                   const Store &store, bool readOnly) {
    const auto type = typeOf(node);
    if (type == "object") {
      add(key, caption(node, name), "object", node);
      addObject(node, key, store, readOnly);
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
    }
  }

  // An array becomes one control per element, which is as far as a schema-driven form goes without
  // a way to add and remove rows. Its length is whatever the schema fixes it at, so a variable
  // array is left to the file and the command line.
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

  // The part of a key's value one control shows: the value itself, or one element of an array.
  static const Value *element(const Field &field, const Value *value) {
    if (value == nullptr || !field.array) {
      return value;
    }
    return value->isArray() && field.element < value->asArray().size()
               ? &value->asArray()[field.element]
               : nullptr;
  }

  // Records a value as the one the store holds. False when it already was.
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

  // The caption, naming the stored value when it changed underneath an edit that still differs.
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

  bool complete() const {
    for (const auto &field : fields_) {
      if (field->type != "object" && field->type != "boolean" && !field->readOnly &&
          field->content.get().empty()) {
        return false;
      }
    }
    return true;
  }

  bool collect(const Group &group, std::vector<SettingUpdate> &updates, Diagnostic &error) const {
    for (size_t index = group.first; index < group.first + group.count; ++index) {
      const auto &field = *fields_[index];
      if (field.type == "object" || field.readOnly || !written(group, field)) {
        continue;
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
        continue;
      }
      Value single;
      if (!value(field, single, error)) {
        return false;
      }
      updates.push_back({field.key, std::move(single)});
    }
    return true;
  }

  bool written(const Group &group, const Field &field) const {
    if (!field.array) {
      return edited(field);
    }
    for (size_t index = group.first; index < group.first + group.count; ++index) {
      const auto &other = *fields_[index];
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

  void control(size_t index, std::vector<ui::Element> &into) {
    using namespace ui;
    auto &field = *fields_[index];
    if (field.type == "object") {
      into.push_back(label(field.key, field.title));
      return;
    }
    if (field.readOnly) {
      const auto shown = field.type == "boolean" ? std::string(field.flag.get() ? "true" : "false")
                                                 : field.content.get();
      into.push_back(label(field.key + suffix(field), field.title + ": " + shown));
      return;
    }
    if (field.type == "boolean") {
      into.push_back(checkbox(field.key + suffix(field), title(field), field.flag.bind()));
      return;
    }
    if (!field.choices.empty()) {
      into.push_back(label(field.key + "-name", title(field) + ": " + field.content.get()));
      std::vector<Element> buttons;
      for (const auto &choice : field.choices) {
        auto spelling = text::format(choice);
        // By index rather than by reference: the element tree outlives this call, and a rebuild
        // would leave a captured pointer naming a field that has moved.
        buttons.push_back(button(field.key + "-" + spelling, spelling,
                                 {lifetime.token(),
                                  [this, index, spelling] {
                                    fields_[index]->content.set(spelling);
                                    status = "Preview updated; not yet applied.";
                                  }},
                                 field.content.get() != spelling));
      }
      into.push_back(row(field.key + "-choices", std::move(buttons)));
      return;
    }
    into.push_back(field_(field));
  }

  static std::string suffix(const Field &field) {
    return field.array ? "-" + std::to_string(field.element) : std::string();
  }

  static ui::Element field_(Field &item) {
    return ui::field(item.key + suffix(item), title(item), item.content.bind());
  }

  // By pointer because ui::State is neither copyable nor movable, and because a field's address
  // has to survive the vector growing while the form is being built.
  std::vector<std::unique_ptr<Field>> fields_;
  std::vector<Group> groups_;
};

} // namespace desktop::settings

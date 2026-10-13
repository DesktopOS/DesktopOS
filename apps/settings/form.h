#pragma once
#include "text.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <settings/path.h>
#include <settings/registry.h>
#include <string>
#include <ui/controls.h>
#include <vector>

namespace desktop::settings {

// The settings form, generated from the installed schemas.
//
// A drop-down list at the top chooses a domain, and the form shows that domain's settings. Edits in
// a domain are kept while another is shown, and Apply writes every domain's edits.
//
// One control per leaf key, chosen by the schema: a boolean is a checkbox, a property with an
// `enum` is a column of radio buttons, a string with `format: "color"` is a color picker,
// bounded numbers annotated with `x-ui-control: "slider"` are horizontal sliders with a readout,
// and anything else is a text field. Each setting has its label -- the title, range and unit the
// schema declares -- in a column the form's labels share,
// and its control beside it. Objects become headed groups, and arrays of booleans become groups of
// checkboxes. Adding a schema property is enough to add a setting here; this file names none.
//
// Slider steps come from `x-ui-step` (one by default); `x-ui-unit` is shown in the label. A key
// under `"readOnly": true` is shown as its label and value rather than a control.
class Form {
public:
  // What one control edits. Text or a flag holds the preview; sliders mirror the numeric text.
  // `type` converts it back to a Value of the right kind on apply.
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
    // A slider's float binding mirrors content on declaration; gestures write back to content.
    // Keeping the stored spelling preserves values between steps until the user moves the slider.
    ui::State<float> number{0};

    // The store's value when this control last loaded from it, in the control's format. A control
    // that differs from it has been edited, and only edited controls are written back.
    std::string loaded;
    bool loadedFlag = false;
    // Set when the store's value changed during an edit. The edit is kept, and the caption shows
    // the new value while they differ.
    bool external = false;
  };

  ui::Lifetime lifetime;
  bool busy = false;
  std::string status = "Preview preferences; changes stay in this window.";
  std::function<void()> save;

  // Builds the controls from every domain's schema and fills them with current values. Domains are
  // ordered with `system` first, then the rest, each alphabetically. The window's registry holds
  // only the system's domains (see main.cpp), but the order holds for any registry it is given.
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
    // Keep showing the same domain across a rebuild, or the first if it has gone.
    if (!shownGroup() && !groups_.empty()) {
      shown_.set(groups_.front().heading);
    }
    load(registry);
  }

  // Shows a domain's settings, by its name; a name with no group leaves the form as it is.
  void select(std::string_view name) {
    for (const auto &group : groups_) {
      if (group.name == name) {
        shown_.set(group.heading);
        return;
      }
    }
  }

  // The name of the domain shown, or empty when there are none.
  std::string selected() const {
    const auto *group = shownGroup();
    return group ? group->name : std::string();
  }

  // Fills every control from the registry's current values, discarding edits.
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

  // Resets the shown domain's controls to their schema defaults, without writing anything. Other
  // domains are left as they are, since their settings are not on screen.
  void restoreDefaults() {
    const auto *group = shownGroup();
    if (!group) {
      return;
    }
    for (size_t index = group->first; index < group->first + group->count; ++index) {
      auto &field = *fields_[index];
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
      // A store uses paths within its domain, so the domain name is stripped on the way in and
      // added back to any key it reports, so failures name the full key the user typed.
      for (auto &update : updates) {
        update.path.erase(0, group.name.size() + 1);
      }
      if (!store->setMany(updates, error) || !store->save(error)) {
        error.path = error.path.empty() ? group.name : group.name + "." + error.path;
        return false;
      }
      // Reloaded from the store, so an edit typed as "1.50" shows as the saved "1.5".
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

  // The control editing a key, for tests that need to type into one.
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
    std::vector<Element> header;
    std::vector<Element> body;
    if (groups_.empty()) {
      header.push_back(label("empty", "No settings schemas are installed."));
    } else {
      std::vector<std::string> headings;
      for (const auto &group : groups_) {
        headings.push_back(group.heading);
      }
      header.push_back(grid("domain-grid",
                            {labelled("domain-row", label("domain-label", "Settings for"),
                                      {comboBox("domain", std::move(headings), shown_.bind())})}));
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
            control(index, items);
            ++index;
          }
          body.push_back(scroll(key + "-items", {grid(key + "-grid", std::move(items))}, 160));
          continue;
        }
        control(index, body);
        ++index;
      }
    }
    // Apply is the default, so Enter in a field applies the form.
    auto apply = defaultButton("apply", busy ? "Applying..." : "Apply",
                               {lifetime.token(),
                                [this] {
                                  if (save) {
                                    save();
                                  }
                                }},
                               !busy && complete());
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
                   label("status", status), std::move(help)}));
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

  // Fields are constructed in place, since ui::State can be neither copied nor moved.
  Field &add(std::string key, std::string title, std::string type, const Value &node) {
    fields_.push_back(std::make_unique<Field>());
    auto &field = *fields_.back();
    field.key = std::move(key);
    field.title = std::move(title);
    field.type = std::move(type);
    field.node = &node;
    return field;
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

  void addObject(const Value &node, const std::string &prefix, const Store &store, bool readOnly) {
    const auto *properties = node.find("properties");
    if (properties == nullptr || !properties->isObject()) {
      return;
    }
    for (const auto &entry : properties->asObject()) {
      addProperty(entry.second, path::join(prefix, entry.first), entry.first, store,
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

  bool complete() const {
    for (const auto &field : fields_) {
      if (field->type != "object" && field->type != "boolean" && !field->readOnly &&
          field->content.get().empty() && !emptyAllowed(*field)) {
        return false;
      }
    }
    return true;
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

  void control(size_t index, std::vector<ui::Element> &into) {
    using namespace ui;
    auto &field = *fields_[index];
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
      std::vector<Element> choices;
      for (const auto &choice : field.choices) {
        auto spelling = text::format(choice);
        choices.push_back(radioButton(
            id + "-" + spelling, spelling, spelling, field.content.bind(),
            {lifetime.token(), [this] { status = "Preview updated; not yet applied."; }}));
      }
      into.push_back(labelled(id + "-choices", label(id + "-name", title(field)),
                              {column(id + "-options", std::move(choices))}, {.alignTop = true}));
      return;
    }
    const auto *schema = field.array && field.node ? field.node->find("items") : field.node;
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

  // The heading of the domain shown, which the drop-down binds to.
  ui::State<std::string> shown_{std::string()};
};

} // namespace desktop::settings

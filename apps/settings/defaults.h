/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Settings window's Default Apps page
 *   Desktop Settings
 **********************************************************/
#pragma once
#include <applications/catalog.h>
#include <applications/ranking.h>
#include <applications/types.h>
#include <optional>
#include <set>
#include <settings/opening.h>
#include <string>
#include <string_view>
#include <ui/controls.h>
#include <ui/settings/form.h>
#include <vector>

namespace desktop::ui {
class WindowHost;
} // namespace desktop::ui

// The Settings window's Default Apps page, which stands in for system.opening: each type of file
// and each URL scheme some installed application opens, which application opens it, and a choice
// of another, which acts at once. See README.md#default-apps.
namespace desktop::settings {

class DefaultsPage {
public:
  // The page, for FormWindow's options. It redraws through `host`, which attach gives it once the
  // window is made.
  Form::Page page();
  void attach(ui::WindowHost &host) { host_ = &host; }

private:
  // A type the page lists: one some installed application opens, or a broader one such a type is
  // beneath, such as sounds above each kind of sound.
  struct Listed {
    std::string type;
    // The type it is beneath: the first it conforms to but data, or none at the top.
    std::string parent;
    // Whether an application opens it, rather than only types beneath it.
    bool opened = false;
  };
  // A row of the table of types as it is shown, the narrower types of those opened beneath them.
  struct Row {
    std::string type;
    unsigned depth = 0;
    bool beneath = false;
  };
  // One of the page's two tables: file types, chosen in system.opening's `types`, or URL schemes,
  // in its `schemes`.
  struct Table {
    std::string_view map;
    // What its rows are, by media type or scheme, and which is selected.
    std::vector<std::string> rows;
    ui::State<std::optional<size_t>> selected{std::nullopt};
    // The selected row by what it is, which the selection follows as rows come and go.
    std::string chosen;
    // The selected row's application as its drop-down shows it.
    ui::State<std::string> application{std::string()};
  };

  // Reads the catalog, the registry and the choices again.
  void load();
  // Lays out the rows of the table of types from the types listed, keeping the selection.
  void arrange();
  std::vector<ui::Element> view();
  ui::Element typesView();
  ui::Element schemesView();
  // The drop-down of the applications that can open the selected row of `table`, and Use Default.
  ui::Element chooser(Table &table, const std::string &key);

  // The types listed beneath `type`, at any depth.
  std::vector<std::string> beneath(const std::string &type) const;
  // The applications that open what `row` of `table` names, in the order the Open service would
  // choose among them, or for a type no application opens itself, those that open a type beneath
  // it, in the order each type beneath it would.
  std::vector<const applications::Handler *> candidates(const Table &table,
                                                        const std::string &row) const;
  // What opens `row` of `table`: the application the Open service would choose, or for a type no
  // application opens itself, the one every type beneath it opens with, or "Several".
  std::string opener(const Table &table, const std::string &row) const;
  // Whether the person chose an application for `row` of `table` or a type beneath it.
  bool chosen(const Table &table, const std::string &row) const;
  // Follows a change of `table`'s selection: the drop-down shows the selected row's application.
  void selected(Table &table);
  // Chooses the application named `name` for the selected row of `table` and every type beneath
  // it that it opens, or with none, forgets those choices, so the system chooses again.
  void choose(Table &table, std::optional<std::string> name);
  // How the page names a row of `table`: a type as the registry describes it, a scheme as it is.
  std::string describe(const Table &table, const std::string &row) const;

  ui::WindowHost *host_ = nullptr;
  ui::Lifetime lifetime_;
  applications::Catalog catalog_;
  applications::Types registry_;
  bool hasRegistry_ = false;
  applications::Chosen types_, schemes_;
  std::vector<Listed> listed_;
  std::vector<Row> rows_;
  // The types whose narrower types are shown beneath them.
  std::set<std::string, std::less<>> open_;
  Table files_{.map = opening::kTypes}, links_{.map = opening::kSchemes};
  std::string status_;
};
} // namespace desktop::settings

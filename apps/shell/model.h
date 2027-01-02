#pragma once
#include "bar.h"
#include "items.h"
#include "statuses.h"
#include <algorithm>
#include <cmath>
#include <ctime>
#include <locale/locale.h>
#include <string>
#include <ui/controls.h>
#include <vector>

namespace desktop::shell {

// What a camera beside the bar takes of its row, across: nothing where there is none.
struct Camera {
  float left = 0;
  float width = 0;
};

// What the bar and the surfaces it opens are made of, apart from the items services publish
// (items.h): the workspace buttons and their menu with its rename dialog, Quick Launch, the current
// window and the clock. The launcher is apart; see launcher.md.
class Model {
public:
  ui::Lifetime lifetime;

  std::function<void()> launcher;
  std::function<void()> dismiss;
  std::function<void(uint32_t)> workspaceMenu;
  std::function<void(uint32_t)> showWorkspace;
  std::function<void()> newWorkspace;
  std::function<void(uint32_t)> renameWorkspace;
  std::function<void()> renamed;
  std::function<void(uint32_t)> deleteWorkspace;
  std::function<void(uint32_t)> resetWorkspace;
  // A workspace dropped on the bar of an output, to move there.
  std::function<void(uint32_t workspace, uint32_t output)> moveWorkspace;
  std::function<void()> currentMenu;
  std::function<void(size_t)> launchPinned;
  std::function<void(size_t)> unpin;
  std::function<void(size_t, size_t)> movePinned;
  std::function<void()> pinCurrent;
  std::function<void()> unpinCurrent;
  std::function<void()> showStatuses;
  std::function<void(const Reported &)> showStatus;

  // The compositor's workspaces in order, with how many windows each holds, the output each is on
  // and whether that output shows it, and the identifier of the one the current output shows. Empty
  // until it answers, which keeps the workspace buttons off the bar.
  struct Workspace {
    uint32_t identifier = 0;
    std::string name;
    uint32_t windows = 0;
    uint32_t output = 0;
    bool displayed = false;
  };
  std::vector<Workspace> workspaces;
  uint32_t shownWorkspace = 0;

  // The windows' statuses, ranked. See services/status.md.
  std::vector<Reported> statuses;

  // The workspace the rename dialog names, and the name being typed in it.
  uint32_t renaming = 0;
  ui::State<std::string> draft{""};

  // The current window, as the compositor reports it, and its program's icon, or null for the
  // generic one. No window, as before the compositor answers, keeps its button off the bar.
  //
  // Whether its program has a launcher entry, which is what Quick Launch starts, and whether it is
  // already there.
  struct Current {
    uint32_t window = 0;
    std::string title;
    std::string application;
    std::shared_ptr<const drawing::Icon> icon;
    bool pinnable = false;
    bool pinned = false;
  };
  Current current;

  // The programs on Quick Launch, in order, which system.panel.quickLaunch names: each as the
  // Loader names it, with its launcher entry's name and icon. One with no entry is left out.
  struct Pinned {
    std::string program;
    std::string name;
    std::shared_ptr<const drawing::Icon> icon;
  };
  std::vector<Pinned> quickLaunch;

  // How wide text is, once the bar has been drawn with a font: in the regular face, and in the
  // tabular one the clock is drawn in, at the scale of the bar being built. Zero before then.
  std::function<float(std::string_view)> measure;
  std::function<float(std::string_view)> measureTabular;

  // The system.region settings' conventions, which the clock is written in, once the shell follows
  // them.
  const locale::Locale *locale = nullptr;

  // An action that calls `action` if it is set when it runs.
  ui::Action call(std::function<void()> &action) {
    return {lifetime.token(), [&action] {
              if (action) {
                action();
              }
            }};
  }

  // An icon for each program on Quick Launch, after the launcher's, which opens it as the launcher
  // does. A secondary press moves it or takes it off.
  void quickLaunchButtons(std::vector<ui::Element> &children) {
    for (size_t index = 0; index < quickLaunch.size(); ++index) {
      const auto &pinned = quickLaunch[index];
      auto at = [this, index](auto &action, auto... more) {
        return ui::Action{lifetime.token(), [&action, index, more...] {
                            if (action) {
                              action(index, more...);
                            }
                          }};
      };
      std::vector<ui::Element> menu{
          ui::menuItem("left", "Move Left", at(movePinned, index - 1), index > 0),
          ui::menuItem("right", "Move Right", at(movePinned, index + 1),
                       index + 1 < quickLaunch.size()),
          ui::separator("moving"), ui::menuItem("unpin", "Unpin from Quick Launch", at(unpin))};
      auto button = controls::application("quick-" + std::to_string(index), pinned.name,
                                          pinned.icon, false, at(launchPinned), std::move(menu));
      button.tooltip = pinned.name;
      children.push_back(std::move(button));
    }
  }

  // The key of a workspace's button on the bar.
  static std::string workspaceKey(uint32_t identifier) {
    return "workspace-" + std::to_string(identifier);
  }

  // A workspace's name, or empty for one the compositor has not listed.
  std::string nameOf(uint32_t identifier) const {
    for (const auto &workspace : workspaces) {
      if (workspace.identifier == identifier) {
        return workspace.name;
      }
    }
    return {};
  }

  // What a secondary press on a workspace's button offers, acting on that workspace, as the menu
  // the shown one's button opens does on it.
  std::vector<ui::Element> workspaceActions(uint32_t identifier) {
    auto on = [this, identifier](std::function<void(uint32_t)> &action) {
      return ui::Action{lifetime.token(), [&action, identifier] {
                          if (action) {
                            action(identifier);
                          }
                        }};
    };
    // The last workspace cannot be deleted, since every window must be in one.
    return {ui::menuItem("rename", "Rename\u2026", on(renameWorkspace)),
            ui::menuItem("delete", "Delete Workspace", on(deleteWorkspace), workspaces.size() > 1),
            ui::menuItem("reset", "Reset Arrangement", on(resetWorkspace)), ui::separator("making"),
            ui::menuItem("new", "New Workspace", call(newWorkspace))};
  }

  // A button for each workspace on `output`, in order. Pressing one shows it, pressing the one
  // that output shows opens its menu, and dragging one onto another output's bar moves it there.
  // See apps/shell/README.md#workspaces.
  void workspaceButtons(std::vector<ui::Element> &children, uint32_t output) {
    auto received = [token = lifetime.token(), this, output](uint32_t workspace) {
      auto alive = token.lock();
      if (alive && *alive && moveWorkspace) {
        moveWorkspace(workspace, output);
      }
    };
    for (size_t index = 0; index < workspaces.size(); ++index) {
      const auto &workspace = workspaces[index];
      if (workspace.output != output) {
        continue;
      }
      auto shown = workspace.displayed;
      auto summary = summarize(statuses, workspace.identifier);
      auto button = controls::workspace(workspaceKey(workspace.identifier), workspace.identifier,
                                        workspace.name, shown, workspace.windows == 0,
                                        {summary.state, summary.progress},
                                        {lifetime.token(),
                                         [this, identifier = workspace.identifier, shown] {
                                           if (shown) {
                                             if (workspaceMenu) {
                                               workspaceMenu(identifier);
                                             }
                                           } else if (showWorkspace) {
                                             showWorkspace(identifier);
                                           }
                                         }},
                                        workspaceActions(workspace.identifier), received);
      button.tooltip = workspace.name + "\n" +
                       (workspace.windows == 0   ? std::string("No windows")
                        : workspace.windows == 1 ? std::string("1 window")
                                                 : std::to_string(workspace.windows) + " windows");
      if (index < 9) {
        button.tooltip += "\nSuper+" + std::to_string(index + 1);
      }
      children.push_back(std::move(button));
    }
  }

  // Where a window dragged by its caption can be dropped to send it to a workspace, in the bar's
  // logical units: each workspace's button on a bar laid out in `tree`, from its top to `height`,
  // the whole panel's. Neighbors meet halfway across the gap between them and the first reaches the
  // bar's left edge, so the pointer finds one anywhere along the strip, pressed against the top of
  // the screen included. The compositor tells which window is dragged and where it may go; see
  // services/windows.md#workspaces.
  struct Target {
    uint32_t workspace = 0;
    ui::Rect area;
  };
  std::vector<Target> workspaceTargets(const ui::Tree &tree, float height) const {
    std::vector<Target> targets;
    for (const auto &workspace : workspaces) {
      if (const auto *button = tree.find(workspaceKey(workspace.identifier))) {
        targets.push_back({workspace.identifier, button->bounds});
      }
    }
    float left = 0;
    for (size_t index = 0; index < targets.size(); ++index) {
      auto &area = targets[index].area;
      auto right = area.x + area.width;
      if (index + 1 < targets.size()) {
        right = (right + targets[index + 1].area.x) / 2;
      }
      area = {left, 0, right - left, height};
      left = right;
    }
    return targets;
  }

  // The local time as the clock shows it, or for its tooltip with the date, the seconds and the
  // zone, as the system.region settings write them.
  std::string clockNow(bool full = false) const {
    auto now = std::time(nullptr);
    if (!locale) {
      return "--:--";
    }
    if (!full) {
      return locale->time(now);
    }
    return locale->date(now, locale::Length::kFull) + "\n" +
           locale->time(now, locale::Length::kMedium) + " " + locale::Locale::zone(now);
  }

  // As wide as the clock's widest reading, so the bar does not shift as the time changes: the
  // widest of the hours at :58, in the conventions and the font the bar is drawn with now. Its
  // figures are tabular, so the reading itself holds still within that width. Measured each time
  // rather than kept, since bars on outputs at different scales measure differently; the text
  // keeps each reading shaped, so it is a lookup.
  float clockWidth() const {
    if (!measureTabular || !locale) {
      return kClockWidth;
    }
    constexpr time_t kSample = 1767574680; // 2026-01-05 00:58 UTC
    float widest = 0;
    for (int hour = 0; hour < 24; ++hour) {
      widest = std::max(widest, measureTabular(locale->time(kSample + hour * 3600)));
    }
    return widest > 0 ? std::ceil(widest) : kClockWidth;
  }

  // The bar of `output`: its workspaces, the launcher, Quick Launch and, where it is on that
  // output, the current window at the left, and at the right the statuses' mark, if any has
  // something to show, `items`, the icons of the items services publish, then the clock. With a
  // camera, the one part is before it and the other after.
  ui::Element view(std::vector<ui::Element> items = {}, uint32_t output = 0,
                   bool showCurrent = true, const Camera &camera = {}) {
    auto time = ui::label("clock", clockNow(), ui::LabelStyle::Tabular);
    time.tooltip = clockNow(true);
    time.width = clockWidth();

    std::vector<ui::Element> children;

    // The workspaces first, then the launcher.
    auto any = std::ranges::any_of(
        workspaces, [output](const Workspace &workspace) { return workspace.output == output; });
    if (any) {
      workspaceButtons(children, output);
      children.push_back(controls::divider("workspaces-end"));
    }
    // The launcher's icon, which Super+Space also answers; see apps/shell/launcher.md.
    auto opener = ui::icon("launcher", ui::Icon::Launcher, "Launcher", {lifetime.token(), [this] {
                                                                          if (launcher) {
                                                                            launcher();
                                                                          }
                                                                        }});
    opener.tooltip = "Launcher (Super+Space)";
    children.push_back(std::move(opener));
    quickLaunchButtons(children);

    // The current window's icon and title, which opens its menu below the bar, as Super+M opens it
    // below the window's icon.
    if (current.window && showCurrent) {
      children.push_back(controls::divider("current-start"));
      auto pinning =
          current.pinned
              ? ui::menuItem("unpin", "Unpin from Quick Launch", call(unpinCurrent))
              : ui::menuItem("pin", "Pin to Quick Launch", call(pinCurrent), current.pinnable);
      auto named = controls::application("current", current.title, current.icon, true,
                                         call(currentMenu), {std::move(pinning)});
      named.tooltip =
          (current.title.empty() ? current.application : current.title) + "\nMenu (Super+M)";
      children.push_back(std::move(named));
    }

    // Everything after this is at the right edge, since a row divides leftover width among
    // zero-width children and this is the only one.
    children.push_back(ui::spacer("gap"));
    if (camera.width > 0) {
      auto before = ui::row("before-camera", std::move(children));
      before.width = std::max(0.0f, camera.left - ui::Arrangement{}.gap);
      auto beside = ui::spacer("camera");
      beside.width = camera.width;
      children.clear();
      children.push_back(ui::spacer("after-gap"));
      return ui::row("bar", {std::move(before), std::move(beside),
                             ui::row("after-camera", rightOf(std::move(children), std::move(items),
                                                             std::move(time)))});
    }
    return ui::row("bar", rightOf(std::move(children), std::move(items), std::move(time)));
  }

  // `children` and then what is at the right of the bar.
  std::vector<ui::Element> rightOf(std::vector<ui::Element> children,
                                   std::vector<ui::Element> items, ui::Element time) {
    if (auto mark = statusMark(statuses, call(showStatuses))) {
      children.push_back(std::move(*mark));
    }
    for (auto &item : items) {
      children.push_back(std::move(item));
    }
    children.push_back(std::move(time));
    return children;
  }

  // The menu a shown workspace's button opens: what its context menu offers, on that workspace.
  ui::Element workspacesView(uint32_t identifier) {
    return ui::menu("workspaces", workspaceActions(identifier), {lifetime.token(), dismiss});
  }

  // The list the statuses' mark opens.
  ui::Element statusesView() {
    return statusList(statuses, lifetime.token(),
                      [this](const Reported &chosen) {
                        if (showStatus) {
                          showStatus(chosen);
                        }
                      },
                      {lifetime.token(), dismiss});
  }

  // The dialog Rename opens: the name, and Rename, the default, so Enter in the field renames.
  ui::Element renameView() {
    auto renaming = ui::defaultButton("confirm", "Rename",
                                      {lifetime.token(),
                                       [this] {
                                         if (renamed) {
                                           renamed();
                                         }
                                       }},
                                      !draft.get().empty());
    auto cancel = ui::button("cancel", "Cancel", {lifetime.token(), [this] {
                                                    if (dismiss) {
                                                      dismiss();
                                                    }
                                                  }});
    auto field =
        ui::field("name", "Workspace name", draft.bind(), {.compact = true, .maxLength = 64});
    return ui::column(
        "rename", {std::move(field), ui::row("buttons", {ui::spacer("before"), std::move(renaming),
                                                         std::move(cancel)})});
  }

  // Each surface's preferred size in logical units. The framework measures heights and divides
  // widths, but does not decide how large a window holding a column should be. A dialog's title is
  // in the caption the compositor draws around it.
  //
  // Menu rows share a selection gutter; a separator sets New Workspace apart from the actions on
  // the one shown. The menu is as tall as ui::menuHeight makes its rows.
  static constexpr float kWorkspacesWidth = 180;

  // The rename dialog: the field over a row of buttons, before the text grows; the field and
  // buttons each grow with it.
  static constexpr float kRenameWidth = 260;
  static constexpr float kRenameHeight = 2 * kPadding + 22 + 4 + 22;

  // The clock's width before the bar has a font to measure it with.
  static constexpr float kClockWidth = 64;
};
} // namespace desktop::shell

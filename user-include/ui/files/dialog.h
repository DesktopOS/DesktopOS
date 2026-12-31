#pragma once
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <ui/controls.h>
#include <ui/files/browser.h>
#include <ui/files/preview_window.h>
#include <vector>

// The system's open, save and Choose Folder dialogs: a Browser with a file name, a choice of file
// types, and the button that chooses. Its browser is an outline that selects several entries, as
// the Files application's is, with a context menu to open and preview them, to which an owner adds
// managing them (Organizer, organizer.h). The Open service shows one in a dialog of an
// application's window, so the application sees only what is chosen; an application asks for one
// with SystemFileDialog (listing.h). It can also be shown as a declared dialog, attaching popup()
// to an element while shown() is true. See library/ui/files.md#dialogs.
namespace desktop::ui::files {

class Export FileDialog {
public:
  // Open chooses a file there is, Save a name to write, and Folder a folder there is: the one
  // shown, or one named in it.
  enum class Mode : uint8_t { Open, Save, Folder };

  // What a Save or a Folder needs before a path is chosen, beyond agreeing to replace a file there.
  struct Check {
    std::string refused; // Why it may not be chosen, for the status line; empty if it may.
    std::string caution; // A sentence the person must agree to first; empty for none.
  };

  struct Request {
    Mode mode = Mode::Open;
    std::string title; // Its caption; "Open", "Save As" or "Choose Folder" when empty.

    // Where it starts: a folder, or a file, whose folder it shows with the file selected. Empty,
    // or one that cannot be listed, starts in `home`.
    std::string path;

    // The name a Save starts with.
    std::string name;

    // The kinds of file it offers, the first chosen at the start. "All files" is added after them.
    // A Folder shows only folders, and offers no kinds.
    std::vector<Filter> filters;

    // A sentence shown above the buttons, such as what choosing gives a program. Optional.
    std::string note;

    // Hears the path chosen: an existing file for Open, for Save a name in an existing folder,
    // which the person has agreed to replace when it exists, and for Folder an existing folder.
    std::function<void(std::string path)> chosen;

    // Checks a path a Save or a Folder would choose, before it asks whether to replace it.
    // Optional: the Open service has a person agree before a program saves a startup file the
    // namespace protects, and refuses a folder no program may be given whole
    // (filesystem::view::withheld).
    std::function<Check(const std::string &path)> check;

    // Hears the dialog closed without a choice. Optional.
    std::function<void()> canceled;
  };

  struct Options {
    // Lists folders, as Browser::Options::load does, through the owner's window host.
    std::function<void(std::string path, uint64_t request)> load;

    // Looks for something below the folder shown, as Browser::Options::search does. Optional.
    std::function<void(std::optional<Query> query, uint64_t request)> search;

    // Where a dialog starts without a usable path.
    std::string home = "/Home";

    // Decodes what its preview window shows (PreviewWindow::Options); without, it has none.
    PreviewWindow::Options preview;

    // The folders whose contents are shown beneath them changed, as an owner following their
    // contents needs to know (Browser::Options::outlined).
    std::function<void()> outlined;

    // The items the table's context menu offers after the dialog's own, which open and preview the
    // selection: cutting, copying, pasting and deleting, as Organizer::menu offers them. Optional.
    std::function<std::vector<Element>()> menu;

    // Popups declared over the dialog besides its own, such as the question Organizer asks before
    // deleting. Optional.
    std::function<std::vector<Popup>()> popups;

    // What is shown beneath the table for now, or nothing, as how far a copy has come
    // (Organizer::notice). Optional.
    std::function<std::optional<Element>()> notice;

    // Rows drag out, and files dropped on the table go to `dropped`, as Browser::Options' do.
    bool drag = false;
    std::function<void(FileList files, std::string folder)> dropped;

    // Names are edited where they are shown, as Browser::Options::renamed has it.
    std::function<std::string(const std::string &path, const std::string &name)> renamed;

    // Dragging a divider changed the columns' widths (Browser::columnWidths).
    std::function<void()> resized;
  };

  explicit FileDialog(Options options);
  FileDialog(const FileDialog &) = delete;
  FileDialog &operator=(const FileDialog &) = delete;

  // How the browser sorts names and writes sizes and times; see Browser::conventions.
  void conventions(locale::Locale locale) { browser_.conventions(std::move(locale)); }

  // Shows the dialog for a request, replacing any shown. The owner rebuilds its declaration.
  void show(Request request);
  bool shown() const { return shown_; }
  // Closes it without a choice, as Cancel does.
  void cancel();

  // The dialog to attach to an element of the owner's declaration while shown(), declared as the
  // popup kPopup.
  Popup popup();
  static constexpr const char *kPopup = "file-dialog";

  // What popup() holds, for a window that shows the dialog as the whole of itself, and its caption.
  Element view();
  std::string title() const;

  // The size it opens at in logical units, as popup() declares it. The Open service opens its
  // dialogs at the size a person last gave one instead (services/open.md#the-powerbox).
  static constexpr float kWidth = 600, kHeight = 420;

  Browser &browser() { return browser_; }

  // The window showing the selected file, which Space opens and closes while the table has focus
  // (PreviewWindow::command, for the owner's commands), declared with the dialog while it is shown,
  // and closed with it. Escape closes it first (PreviewWindow::accept, for the owner's intercept).
  PreviewWindow &preview() { return preview_; }
  // The name typed or selected, and what the status line says.
  const std::string &name() const { return name_.get(); }
  void name(std::string value) { name_.set(std::move(value)); }
  const std::string &message() const { return message_; }

  // What the Open, Save or Choose button does: opens a folder the name names, goes to a path typed
  // with a slash, chooses a file, or asks before replacing one or saving where the request's check
  // cautions. For a Folder, it chooses the folder the name names, or with no name the one shown.
  // A name is taken in where().
  void accept();
  // What double-clicking an item does: Open or Save with its name in the folder holding it, or
  // for a Folder, Choose.
  void choose(const Item &item);
  // The folder a name is taken in: the one holding the selection, which may be one opened beneath
  // the folder shown or found below it, or the folder shown when nothing is selected. A Save takes
  // neither its folder nor its name from a selection only searching made (Browser::leading).
  std::string where() const;
  // Whether a Save or a Folder waits for the person to agree to replace a file, or to the check's
  // caution.
  bool confirming() const { return !confirming_.empty(); }
  void replace();

  // Whether names beginning with a dot are shown, as system.files.showHidden says.
  void showHidden(bool shown) { browser_.showHidden(shown); }

  // Sees the dialog's input before its host does, as Popup::intercept does.
  std::function<bool(const window::Event &)> intercept;

  // Hears the dialog close, whether a path was chosen or not, before `chosen` or `canceled` does.
  std::function<void()> closed;

  // Hears the folder its browser shows, when the dialog is shown and whenever another is listed,
  // as Browser::Options::shown does.
  std::function<void(const std::string &folder)> folderShown;

private:
  // The selection, where a person or an Open means it.
  const Item *selected() const;
  // Accept with a name in a folder, and Choose with a folder's name in one.
  void acceptIn(const std::string &folder, const std::string &typed);
  void acceptFolder(const std::string &folder, const std::string &typed);
  std::vector<Element> contextMenu();
  // Chooses `path` once the request's check allows it, asking first where it cautions or, with
  // `replacing`, a file is there.
  void confirm(const std::string &path, bool replacing);
  void finish(std::string path);
  void filterChanged();

  Lifetime lifetime_;
  Options options_;
  Browser browser_;
  PreviewWindow preview_;
  Request request_;
  bool shown_ = false;
  State<std::string> name_{std::string()};
  State<std::string> type_{std::string()};
  std::vector<Filter> filters_;
  std::string message_;
  std::string confirming_; // the path a Save or a Folder waits for the person to agree to
  bool replacing_ = false; // whether a file is there
  std::string caution_;    // what the person agrees to beyond replacing it
};
} // namespace desktop::ui::files
